#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef const unsigned char* (BRIDGE_MS* nocopy_string_fn)(unsigned int);
typedef const unsigned char* (BRIDGE_MS* nocopy_stringi_fn)(unsigned int, unsigned int);
typedef void (BRIDGE_MS* nocopy_integerv_fn)(unsigned int, int*);
typedef void (BRIDGE_MS* nocopy_integer64v_fn)(unsigned int, long long*);
typedef void (BRIDGE_MS* nocopy_floatv_fn)(unsigned int, float*);

enum { kNocopyVersion = 0x1F02, kNocopyExtensions = 0x1F03, kNocopyGlsl = 0x8B8C, kNocopyMajor = 0x821B,
       kNocopyMinor = 0x821C, kNocopyCount = 0x821D };

static nocopy_string_fn g_nocopy_string;
static nocopy_stringi_fn g_nocopy_stringi;
static nocopy_integerv_fn g_nocopy_integerv;
static nocopy_integer64v_fn g_nocopy_integer64v;
static nocopy_floatv_fn g_nocopy_floatv;
static int g_nocopy_mode = -1, g_nocopy_driver_count = -1, g_nocopy_kept;
static unsigned int* g_nocopy_map;

static int nocopy_mode(void) {
  if (g_nocopy_mode < 0) {
    const char* mode = getenv("BLOX7_GL_NO_COPY_IMAGE");
    g_nocopy_mode = !mode || !*mode || strcmp(mode, "0") == 0 ? 0 : strcmp(mode, "3.1") == 0 ? 2 : 1;
    if (g_nocopy_mode)
      fprintf(stderr, "[test] the driver hides copy image and says OpenGL ES 3.%d\n", g_nocopy_mode - 1);
  }
  return g_nocopy_mode;
}

static int nocopy_hidden(const char* name, size_t n) {
  static const char* const names[] = {"GL_EXT_copy_image", "GL_OES_copy_image", "GL_NV_copy_image",
                                      "GL_KHR_texture_compression_astc_ldr", "GL_KHR_texture_compression_astc_hdr",
                                      "GL_KHR_texture_compression_astc_sliced_3d", "GL_OES_texture_compression_astc"};
  for (size_t i = 0; i < sizeof names / sizeof names[0]; i++)
    if (strlen(names[i]) == n && memcmp(names[i], name, n) == 0) return 1;
  return 0;
}

static const char* nocopy_filter(const char* list) {
  static char* seen[4];
  static char* kept[4];
  int i = 0;
  for (; i < 4 && seen[i]; i++)
    if (strcmp(seen[i], list) == 0) return kept[i];
  const size_t n = strlen(list);
  char* in = i < 4 ? malloc(n + 1) : NULL;
  char* out = in ? malloc(n + 1) : NULL;
  if (!out) {
    free(in);
    return list;
  }
  memcpy(in, list, n + 1);
  size_t used = 0;
  for (const char* p = list; *p;) {
    while (*p == ' ') p++;
    const char* end = p;
    while (*end && *end != ' ') end++;
    if (end > p && !nocopy_hidden(p, (size_t)(end - p))) {
      if (used) out[used++] = ' ';
      memcpy(out + used, p, (size_t)(end - p));
      used += (size_t)(end - p);
    }
    p = end;
  }
  out[used] = '\0';
  seen[i] = in;
  kept[i] = out;
  return out;
}

static const char* nocopy_version(const char* value, const char* prefix, const char* number, char* buffer, size_t size) {
  const size_t n = strlen(prefix);
  if (strncmp(value, prefix, n) != 0) return value;
  const char* rest = value + n;
  while ((*rest >= '0' && *rest <= '9') || *rest == '.') rest++;
  snprintf(buffer, size, "%s%s%s", prefix, number, rest);
  return buffer;
}

static BRIDGE_MS const unsigned char* nocopy_get_string(unsigned int name) {
  static char version[256], glsl[256];
  const char* value = (const char*)g_nocopy_string(name);
  if (!value) return NULL;
  if (name == kNocopyExtensions) return (const unsigned char*)nocopy_filter(value);
  if (name == kNocopyVersion)
    return (const unsigned char*)nocopy_version(value, "OpenGL ES ", g_nocopy_mode == 2 ? "3.1" : "3.0", version,
                                                sizeof version);
  if (name == kNocopyGlsl)
    return (const unsigned char*)nocopy_version(value, "OpenGL ES GLSL ES ", g_nocopy_mode == 2 ? "3.10" : "3.00", glsl,
                                                sizeof glsl);
  return (const unsigned char*)value;
}

static int nocopy_kept(void) {
  int count = 0;
  g_nocopy_integerv(kNocopyCount, &count);
  if (count != g_nocopy_driver_count) {
    free(g_nocopy_map);
    g_nocopy_map = count > 0 ? malloc(sizeof *g_nocopy_map * (size_t)count) : NULL;
    g_nocopy_kept = 0;
    for (int i = 0; g_nocopy_map && i < count; i++) {
      const char* name = (const char*)g_nocopy_stringi(kNocopyExtensions, (unsigned int)i);
      if (name && !nocopy_hidden(name, strlen(name))) g_nocopy_map[g_nocopy_kept++] = (unsigned int)i;
    }
    g_nocopy_driver_count = count;
  }
  return g_nocopy_kept;
}

static BRIDGE_MS const unsigned char* nocopy_get_stringi(unsigned int name, unsigned int index) {
  if (name != kNocopyExtensions || !g_nocopy_integerv) return g_nocopy_stringi(name, index);
  const int kept = nocopy_kept();
  return g_nocopy_stringi(name, index < (unsigned int)kept ? g_nocopy_map[index]
                                                           : (unsigned int)g_nocopy_driver_count + index);
}

static int nocopy_fix(unsigned int pname, long long* value) {
  if (pname == kNocopyCount) *value = nocopy_kept();
  else if (pname == kNocopyMajor) *value = 3;
  else if (pname == kNocopyMinor) *value = g_nocopy_mode - 1;
  else return 0;
  return 1;
}

static BRIDGE_MS void nocopy_get_integerv(unsigned int pname, int* data) {
  long long value = 0;
  g_nocopy_integerv(pname, data);
  if (data && nocopy_fix(pname, &value)) *data = (int)value;
}

static BRIDGE_MS void nocopy_get_integer64v(unsigned int pname, long long* data) {
  long long value = 0;
  g_nocopy_integer64v(pname, data);
  if (data && nocopy_fix(pname, &value)) *data = value;
}

static BRIDGE_MS void nocopy_get_floatv(unsigned int pname, float* data) {
  long long value = 0;
  g_nocopy_floatv(pname, data);
  if (data && nocopy_fix(pname, &value)) *data = (float)value;
}

static void* nocopy_lookup(const char* name) {
  void* p = lookup_gl(name);
  if (!p || !nocopy_mode()) return p;
  if (strncmp(name, "glCopyImageSubData", 18) == 0) return NULL;
  if (strcmp(name, "glGetString") == 0) {
    g_nocopy_string = (nocopy_string_fn)p;
    return (void*)nocopy_get_string;
  }
  if (strcmp(name, "glGetStringi") == 0) {
    g_nocopy_stringi = (nocopy_stringi_fn)p;
    return (void*)nocopy_get_stringi;
  }
  if (strcmp(name, "glGetIntegerv") == 0) {
    g_nocopy_integerv = (nocopy_integerv_fn)p;
    return (void*)nocopy_get_integerv;
  }
  if (strcmp(name, "glGetInteger64v") == 0) {
    g_nocopy_integer64v = (nocopy_integer64v_fn)p;
    return (void*)nocopy_get_integer64v;
  }
  if (strcmp(name, "glGetFloatv") == 0) {
    g_nocopy_floatv = (nocopy_floatv_fn)p;
    return (void*)nocopy_get_floatv;
  }
  return p;
}
