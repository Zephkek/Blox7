#define _GNU_SOURCE
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

typedef struct AAsset AAsset;

static AAsset* (*g_open)(void*, const char*, int);
static off_t (*g_length)(AAsset*);
static int (*g_read)(AAsset*, void*, size_t);
static void (*g_close)(AAsset*);
static int g_failed, g_probes;
static char g_base[256];

int stat(const char* path, struct stat* st) {
  static int (*real)(const char*, struct stat*);
  if (!real) real = (int (*)(const char*, struct stat*))dlsym(RTLD_NEXT, "stat");
  if (strstr(path, "assets")) g_probes++;
  return real(path, st);
}

int access(const char* path, int mode) {
  static int (*real)(const char*, int);
  if (!real) real = (int (*)(const char*, int))dlsym(RTLD_NEXT, "access");
  if (strstr(path, "assets")) g_probes++;
  return real(path, mode);
}

static void expect(int ok, const char* what) {
  if (!ok) {
    printf("FAILED: %s\n", what);
    g_failed = 1;
  }
}

static void put(const char* relative, const char* text) {
  char path[512];
  snprintf(path, sizeof path, "%s/%s", g_base, relative);
  for (char* slash = strchr(path + strlen(g_base) + 1, '/'); slash; slash = strchr(slash + 1, '/')) {
    *slash = 0;
    mkdir(path, 0700);
    *slash = '/';
  }
  FILE* f = fopen(path, "wb");
  if (!f || fputs(text, f) < 0) {
    printf("FAILED: cannot write %s: %s\n", path, strerror(errno));
    exit(1);
  }
  fclose(f);
}

static int opens(const char* name, const char* text) {
  AAsset* a = g_open(&g_failed, name, 0);
  if (!a) return 0;
  char buf[64] = "";
  const int ok = g_length(a) == (off_t)strlen(text) && g_read(a, buf, sizeof buf - 1) == (int)strlen(text) &&
                 strcmp(buf, text) == 0;
  g_close(a);
  return ok;
}

static int probes_of(const char* name) {
  g_probes = 0;
  AAsset* a = g_open(&g_failed, name, 0);
  if (a) g_close(a);
  return g_probes;
}

int main(int argc, char** argv) {
  if (argc < 2) {
    printf("usage: assetroot_test <path of libandroid.so>\n");
    return 2;
  }
  void* stub = dlopen(argv[1], RTLD_NOW);
  if (!stub) {
    printf("FAILED: dlopen %s: %s\n", argv[1], dlerror());
    return 1;
  }
  snprintf(g_base, sizeof g_base, "/tmp/assetroot-%d", getpid());
  if (mkdir(g_base, 0700) != 0) return 2;
  put("payload/assets/content/fonts/a.ttf", "content font");
  put("payload/assets/android/fonts/b.ttf", "android font");
  put("payload/assets/ExtraContent/textures/c.dds", "extra texture");
  char content[512];
  snprintf(content, sizeof content, "%s/payload/assets/content/", g_base);
  unsetenv("BLOX7_ASSET_ROOT");
  setenv("BLOX7_ASSET_PATH", content, 1);
  if (chdir(g_base) != 0) return 2;
  g_open = (AAsset * (*)(void*, const char*, int)) dlsym(stub, "AAssetManager_open");
  g_length = (off_t(*)(AAsset*))dlsym(stub, "AAsset_getLength");
  g_read = (int (*)(AAsset*, void*, size_t))dlsym(stub, "AAsset_read");
  g_close = (void (*)(AAsset*))dlsym(stub, "AAsset_close");
  if (!g_open || !g_length || !g_read || !g_close) return 2;

  expect(opens("content/fonts/a.ttf", "content font"), "assets under BLOX7_ASSET_PATH's parent open without rbx_bin");
  expect(opens("android/fonts/b.ttf", "android font"), "an unprefixed name opens");
  expect(opens("assets/android/fonts/b.ttf", "android font"), "an assets/ name opens");
  expect(opens("textures/c.dds", "extra texture"), "an ExtraContent name opens");
  expect(!opens("content/../payload/x", "x"), "a name with .. is refused");
  const int first_miss = probes_of("android/fonts/missing.ttf");
  int later = 0;
  for (int i = 0; i < 5; i++) later += probes_of("android/fonts/missing.ttf");
  printf("a missing unprefixed asset: %d probes the first time, %d in the next 5 opens\n", first_miss, later);
  expect(first_miss == 2, "a missing unprefixed asset is looked for once in each folder");
  expect(later == 0, "a missing asset is not looked for again");
  probes_of("android/fonts/b.ttf");
  const int hit = probes_of("android/fonts/b.ttf");
  printf("an asset opened before: %d probes\n", hit);
  expect(hit == 0, "an asset opened before is not looked for again");
  static const char* const kMade[] = {"payload/assets/content/fonts/a.ttf", "payload/assets/android/fonts/b.ttf",
                                      "payload/assets/ExtraContent/textures/c.dds", "payload/assets/content/fonts",
                                      "payload/assets/content", "payload/assets/android/fonts", "payload/assets/android",
                                      "payload/assets/ExtraContent/textures", "payload/assets/ExtraContent",
                                      "payload/assets", "payload"};
  for (size_t i = 0; i < sizeof kMade / sizeof *kMade; i++) {
    char path[512];
    snprintf(path, sizeof path, "%s/%s", g_base, kMade[i]);
    if (remove(path) != 0) printf("FAILED: cannot remove %s: %s\n", path, strerror(errno));
  }
  if (chdir("/") != 0 || rmdir(g_base) != 0) printf("FAILED: cannot remove %s\n", g_base);
  if (!g_failed) printf("ok\n");
  return g_failed;
}
