#include <dlfcn.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#if defined(FIRST)
__attribute__((constructor)) static void slowly(void) { usleep(400000); }
int first_value(void) { return 41; }
#elif defined(SECOND)
int first_value(void);
static int g_value;
__attribute__((constructor)) static void ready(void) { g_value = first_value() + 1; }
int second_value(void) { return g_value; }
#else
static volatile int g_loaded;

static void* load(void* arg) {
  void* lib = dlopen(arg, RTLD_NOW);
  int (*value)(void) = NULL;
  if (lib) *(void**)&value = dlsym(lib, "second_value");
  g_loaded = value ? value() : -1;
  if (!lib) printf("     %s\n", dlerror());
  return NULL;
}

int main(int argc, char** argv) {
  setvbuf(stdout, NULL, _IONBF, 0);
  if (argc < 2) return 2;
  pthread_t thread;
  pthread_create(&thread, NULL, load, argv[1]);
  int refused = 0;
  for (int i = 0; i < 40; i++) {
    usleep(10000);
    refused += dlopen("libdoes-not-exist.so", RTLD_NOW) == NULL;
  }
  pthread_join(thread, NULL);
  const int ok = g_loaded == 42 && refused == 40;
  printf("%s a library loads while other threads ask for missing ones (value %d, %d refused)\n", ok ? "ok  " : "FAIL", g_loaded, refused);
  printf(ok ? "ok\n" : "FAILED\n");
  return !ok;
}
#endif
