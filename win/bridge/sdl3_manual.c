#include <dirent.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdarg.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "bridge_common.h"
#include "vulkan_bridge.h"

extern __attribute__((visibility("hidden"))) void* bridge_module_kEntries;

void gles_bridge_resolve(void* (*lookup)(const char*));
void* gles_bridge_resolve_export(const char* name);
void gles_window_current(void);
void gles_window_reset(void);
void gles_attrib_flush(void);
void gles_attrib_current(void);
void gles_reset_status_source(void* status);
void gles_device_source(void* current_display, void* display_attrib, void* device_attrib);
void gles_end_if_context_lost(const char* failed);
int gles_bridge_always_has(const char* name);
int gles_program_cache(const char* dir);

static void* real(const char* name) { return __w32_pe_symbol(bridge_module_kEntries, name); }

static const char* windows_path(const char* file, char* buffer, size_t capacity) {
  return file && __w32_win32_path(file, buffer, capacity) == 0 ? buffer : file;
}

BRIDGE_EXPORT SDL_IOStream* SDL_IOFromFile(const char* file, const char* mode) {
  static SDL_IOStream* (BRIDGE_MS *from_file)(const char*, const char*);
  if (!from_file) from_file = (SDL_IOStream* (BRIDGE_MS*)(const char*, const char*))real("SDL_IOFromFile");
  char path[1024];
  return from_file(windows_path(file, path, sizeof path), mode);
}

BRIDGE_EXPORT bool SDL_SetErrorV(const char* fmt, va_list ap) {
  static bool (BRIDGE_MS *set_error)(const char*, ...);
  if (!set_error) set_error = (bool (BRIDGE_MS*)(const char*, ...))real("SDL_SetError");
  char text[1024];
  vsnprintf(text, sizeof text, fmt, ap);
  return set_error("%s", text);
}

BRIDGE_EXPORT bool SDL_SetError(const char* fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  bool r = SDL_SetErrorV(fmt, ap);
  va_end(ap);
  return r;
}

static void* (BRIDGE_MS* g_real_gl_get_proc)(const char*);

static void* lookup_gl(const char* name) {
  if (!g_real_gl_get_proc) g_real_gl_get_proc = (void* (BRIDGE_MS*)(const char*))real("SDL_GL_GetProcAddress");
  return g_real_gl_get_proc(name);
}

#ifdef BLOX7_GL_DEBUG
#include "../test/gl_debug.h"
#endif
#ifdef BLOX7_GL_NO_COPY_IMAGE
#include "../test/gl_no_copy_image.h"
#endif
#ifdef BLOX7_GL_FILTER_COUNT
#include "../test/gl_filter_count.h"
#endif

enum { kFormatFromSystem = 0x1000 };

typedef uint32_t (BRIDGE_MS* format_message_fn)(uint32_t, const void*, uint32_t, uint32_t, uint16_t*, uint32_t, void*);

static struct {
  SDL_Window* window;
  void* dc;
  int (BRIDGE_MS* swap)(void*);
  void* (BRIDGE_MS* module)(const uint16_t*);
  uint32_t (BRIDGE_MS* last_error)(void);
  format_message_fn format;
} g_wgl;

static void wgl_track(SDL_Window* window, SDL_GLContext context) {
  if (!g_wgl.module) {
    void* kernel = __w32_pe_open("kernel32.dll");
    g_wgl.last_error = (uint32_t (BRIDGE_MS*)(void))__w32_pe_symbol(kernel, "GetLastError");
    g_wgl.format = (format_message_fn)__w32_pe_symbol(kernel, "FormatMessageW");
    g_wgl.module = (void* (BRIDGE_MS*)(const uint16_t*))__w32_pe_symbol(kernel, "GetModuleHandleW");
  }
  void* opengl = window && context && g_wgl.module && g_wgl.last_error ? g_wgl.module(u"opengl32.dll") : NULL;
  void* (BRIDGE_MS *current_context)(void) = (void* (BRIDGE_MS*)(void))__w32_pe_symbol(opengl, "wglGetCurrentContext");
  void* (BRIDGE_MS *current_dc)(void) = (void* (BRIDGE_MS*)(void))__w32_pe_symbol(opengl, "wglGetCurrentDC");
  int (BRIDGE_MS *swap)(void*) = (int (BRIDGE_MS*)(void*))__w32_pe_symbol(opengl, "wglSwapBuffers");
  void* dc = current_context && current_dc && swap && current_context() == context ? current_dc() : NULL;
  if (dc && dc == SDL_GetPointerProperty(SDL_GetWindowProperties(window), SDL_PROP_WINDOW_WIN32_HDC_POINTER, NULL)) {
    g_wgl.dc = dc;
    g_wgl.swap = swap;
  } else {
    window = NULL;
  }
  __atomic_store_n(&g_wgl.window, window, __ATOMIC_RELEASE);
}

__attribute__((noinline)) static bool wgl_swap_failed(void) {
  const uint32_t error = g_wgl.last_error();
  uint16_t text[1024];
  const uint32_t length = g_wgl.format ? g_wgl.format(kFormatFromSystem, NULL, error, 0, text, 1024, NULL) : 0;
  size_t end = 0;
  text[length] = 0;
  while (text[end] && text[end] != '\r') end++;
  text[end] = 0;
  char* message = SDL_iconv_string("UTF-8", "UTF-16LE", (const char*)text, (end + 1) * sizeof text[0]);
  SDL_SetError("SwapBuffers(): %s", message);
  SDL_free(message);
  return false;
}

BRIDGE_EXPORT SDL_GLContext SDL_GL_CreateContext(SDL_Window* window) {
  static SDL_GLContext (BRIDGE_MS *create)(SDL_Window*);
  static void* implementation;
  if (!create) create = (SDL_GLContext (BRIDGE_MS*)(SDL_Window*))real("SDL_GL_CreateContext");
#ifdef BLOX7_GL_DEBUG
  gldbg_before_create();
#endif
  gles_attrib_flush();
  SDL_GLContext context = create(window);
  wgl_track(window, context);
  if (context) {
    void* get_string = lookup_gl("glGetString");
    if (!implementation || get_string != implementation) {
      implementation = get_string;
#ifdef BLOX7_GL_NO_COPY_IMAGE
      gles_bridge_resolve(nocopy_lookup);
#elif defined(BLOX7_GL_FILTER_COUNT)
      gles_bridge_resolve(filter_lookup);
#else
      gles_bridge_resolve(lookup_gl);
#endif
    }
    void* status = lookup_gl("glGetGraphicsResetStatus");
    if (!status) status = lookup_gl("glGetGraphicsResetStatusKHR");
    if (!status) status = lookup_gl("glGetGraphicsResetStatusEXT");
    gles_reset_status_source(status);
    gles_device_source(lookup_gl("eglGetCurrentDisplay"), lookup_gl("eglQueryDisplayAttribEXT"),
                       lookup_gl("eglQueryDeviceAttribEXT"));
    gles_window_reset();
    gles_attrib_current();
  }
  return context;
}

BRIDGE_EXPORT bool SDL_GL_MakeCurrent(SDL_Window* window, SDL_GLContext context) {
  static bool (BRIDGE_MS *make_current)(SDL_Window*, SDL_GLContext);
  if (!make_current) make_current = (bool (BRIDGE_MS*)(SDL_Window*, SDL_GLContext))real("SDL_GL_MakeCurrent");
  gles_attrib_flush();
  const bool ok = make_current(window, context);
  wgl_track(ok ? window : NULL, context);
  if (ok && context) {
    gles_attrib_current();
    gles_window_current();
  }
#ifdef BLOX7_GL_DEBUG
  if (ok && context) gldbg_after_current(lookup_gl);
#endif
  return ok;
}

#ifdef BLOX7_FRAME_DUMP
#include "../test/frame_dump.h"
#endif
#ifdef BLOX7_GL_LOSE_CONTEXT
#include "../test/gl_lose_context.h"
#endif

BRIDGE_EXPORT bool SDL_GL_SwapWindow(SDL_Window* window) {
  static bool (BRIDGE_MS *swap)(SDL_Window*);
  if (!swap) swap = (bool (BRIDGE_MS*)(SDL_Window*))real("SDL_GL_SwapWindow");
  gles_attrib_flush();
#ifdef BLOX7_FRAME_DUMP
  frame_dump(window, lookup_gl);
#endif
#ifdef BLOX7_GL_LOSE_CONTEXT
  losec_before_swap(lookup_gl);
#endif
  __w32_present_begin();
  const bool ok = window && window == __atomic_load_n(&g_wgl.window, __ATOMIC_ACQUIRE)
                      ? g_wgl.swap(g_wgl.dc) || wgl_swap_failed()
                      : swap(window);
#ifdef BLOX7_GL_LOSE_CONTEXT
  losec_after_swap(ok, lookup_gl);
#endif
  if (__builtin_expect(!ok, 0)) gles_end_if_context_lost("the swap");
  __w32_frame_beat();
#ifdef BLOX7_GL_FILTER_COUNT
  filter_after_swap();
#endif
  return ok;
}

BRIDGE_EXPORT SDL_FunctionPointer SDL_GL_GetProcAddress(const char* name) {
#ifdef BLOX7_GL_NO_COPY_IMAGE
  if (!nocopy_lookup(name) && !gles_bridge_always_has(name)) return NULL;
#endif
  if (!lookup_gl(name) && !gles_bridge_always_has(name)) return NULL;
  return (SDL_FunctionPointer)gles_bridge_resolve_export(name);
}

static struct {
  SDL_EGLAttribArrayCallback platform;
  SDL_EGLIntArrayCallback surface, context;
  void* userdata;
} g_egl;

static BRIDGE_MS SDL_EGLAttrib* egl_platform(void* unused) {
  (void)unused;
  bridge_attach();
  return g_egl.platform(g_egl.userdata);
}

static BRIDGE_MS SDL_EGLint* egl_surface(void* unused, SDL_EGLDisplay display, SDL_EGLConfig config) {
  (void)unused;
  bridge_attach();
  return g_egl.surface(g_egl.userdata, display, config);
}

static BRIDGE_MS SDL_EGLint* egl_context(void* unused, SDL_EGLDisplay display, SDL_EGLConfig config) {
  (void)unused;
  bridge_attach();
  return g_egl.context(g_egl.userdata, display, config);
}

BRIDGE_EXPORT void SDL_EGL_SetAttributeCallbacks(SDL_EGLAttribArrayCallback platform, SDL_EGLIntArrayCallback surface,
                                                 SDL_EGLIntArrayCallback context, void* userdata) {
  static void (BRIDGE_MS *set)(void*, void*, void*, void*);
  if (!set) set = (void (BRIDGE_MS*)(void*, void*, void*, void*))real("SDL_EGL_SetAttributeCallbacks");
  g_egl.platform = platform;
  g_egl.surface = surface;
  g_egl.context = context;
  g_egl.userdata = userdata;
  set(platform ? (void*)egl_platform : NULL, surface ? (void*)egl_surface : NULL, context ? (void*)egl_context : NULL, NULL);
}

typedef long long blob_size;
typedef void (BRIDGE_MS* blob_set_fn)(const void*, blob_size, const void*, blob_size);
typedef blob_size (BRIDGE_MS* blob_get_fn)(const void*, blob_size, void*, blob_size);

struct blob_job {
  struct blob_job* next;
  blob_size size;
  char* path;
  char value[];
};

static char g_blob_dir[768];
static time_t g_blob_since;
static int g_blob_marks;
static pthread_mutex_t g_blob_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_blob_wake = PTHREAD_COND_INITIALIZER;
static struct blob_job *g_blob_jobs, **g_blob_last = &g_blob_jobs;
static int g_blob_keeper;

static int blob_path(const void* key, blob_size key_size, char* out, size_t capacity) {
  const unsigned char* k = (const unsigned char*)key;
  if (key_size <= 0 || key_size > 64) return 0;
  size_t used = (size_t)snprintf(out, capacity, "%s/", g_blob_dir);
  if (used + (size_t)key_size * 2 + 1 > capacity) return 0;
  for (blob_size i = 0; i < key_size; i++) used += (size_t)snprintf(out + used, capacity - used, "%02x", k[i]);
  return 1;
}

static void blob_store(const char* path, const void* value, blob_size size) {
  static int serial;
  char temp[1100];
  snprintf(temp, sizeof temp, "%s.%d.%d.tmp", path, (int)getpid(), __atomic_fetch_add(&serial, 1, __ATOMIC_RELAXED));
  FILE* f = fopen(temp, "wb");
  if (!f) return;
  const int ok = fwrite(value, 1, (size_t)size, f) == (size_t)size;
  if (fclose(f) != 0 || !ok || rename(temp, path) != 0) remove(temp);
}

static int blob_queue(const char* path, const void* value, blob_size size) {
  const size_t length = strlen(path) + 1;
  struct blob_job* job = g_blob_keeper ? malloc(sizeof *job + (size_t)size + length) : NULL;
  if (!job) return 0;
  job->next = NULL;
  job->size = size;
  job->path = job->value + size;
  if (size) memcpy(job->value, value, (size_t)size);
  memcpy(job->path, path, length);
  pthread_mutex_lock(&g_blob_lock);
  *g_blob_last = job;
  g_blob_last = &job->next;
  pthread_cond_signal(&g_blob_wake);
  pthread_mutex_unlock(&g_blob_lock);
  return 1;
}

static blob_size blob_queued(const char* path, void* value, blob_size value_size) {
  const struct blob_job* found = NULL;
  pthread_mutex_lock(&g_blob_lock);
  for (const struct blob_job* job = g_blob_jobs; job; job = job->next)
    if (job->size && strcmp(job->path, path) == 0) found = job;
  const blob_size size = found ? found->size : 0;
  if (size && value && value_size >= size) memcpy(value, found->value, (size_t)size);
  pthread_mutex_unlock(&g_blob_lock);
  return size;
}

static BRIDGE_MS void blob_set(const void* key, blob_size key_size, const void* value, blob_size value_size) {
  bridge_attach();
  char path[1024];
  if (value_size <= 0 || !blob_path(key, key_size, path, sizeof path)) return;
  if (!blob_queue(path, value, value_size)) blob_store(path, value, value_size);
}

static BRIDGE_MS blob_size blob_get(const void* key, blob_size key_size, void* value, blob_size value_size) {
  bridge_attach();
  char path[1024];
  if (!blob_path(key, key_size, path, sizeof path)) return 0;
  blob_size size = blob_queued(path, value, value_size);
  if (size) return size;
  FILE* f = fopen(path, "rb");
  if (!f) return 0;
  struct stat st;
  if (fseek(f, 0, SEEK_END) == 0) size = (blob_size)ftell(f);
  if (size > 0 && value && value_size >= size &&
      (fseek(f, 0, SEEK_SET) != 0 || fread(value, 1, (size_t)size, f) != (size_t)size))
    size = 0;
  const int stale = size > 0 && value && __atomic_load_n(&g_blob_marks, __ATOMIC_RELAXED) &&
                    fstat(fileno(f), &st) == 0 && st.st_mtime < g_blob_since;
  fclose(f);
  if (stale) blob_queue(path, NULL, 0);
  return size > 0 ? size : 0;
}

struct blob_aged {
  time_t when;
  long long size;
  char name[160];
};

static int blob_older(const void* a, const void* b) {
  const time_t x = ((const struct blob_aged*)a)->when, y = ((const struct blob_aged*)b)->when;
  return (x > y) - (x < y);
}

static long long blob_trim(const char* dir, long long limit) {
  DIR* d = opendir(dir);
  if (!d) return 0;
  struct blob_aged* files = NULL;
  size_t count = 0, capacity = 0;
  long long total = 0;
  struct dirent* e;
  char path[1024];
  while ((e = readdir(d))) {
    struct stat st;
    const size_t n = strlen(e->d_name);
    snprintf(path, sizeof path, "%s/%s", dir, e->d_name);
    if (n > 4 && strcmp(e->d_name + n - 4, ".tmp") == 0) remove(path);
    if (e->d_name[0] == '.' || n >= sizeof files->name || stat(path, &st) != 0 ||
        !S_ISREG(st.st_mode))
      continue;
    total += st.st_size;
    if (count == capacity) {
      const size_t more = capacity ? capacity * 2 : 256;
      struct blob_aged* grown = realloc(files, more * sizeof *files);
      if (!grown) continue;
      files = grown;
      capacity = more;
    }
    files[count].when = st.st_mtime;
    files[count].size = st.st_size;
    snprintf(files[count++].name, sizeof files->name, "%s", e->d_name);
  }
  closedir(d);
  if (total > limit && count) {
    qsort(files, count, sizeof *files, blob_older);
    for (size_t i = 0; i < count && total > limit / 4 * 3; i++) {
      snprintf(path, sizeof path, "%s/%s", dir, files[i].name);
      if (remove(path) == 0) total -= files[i].size;
    }
  }
  free(files);
  return total;
}

enum { kBlobCacheBytes = 96 << 20 };

static void* blob_keeper(void* dir) {
  const long long total = blob_trim(dir, kBlobCacheBytes);
  free(dir);
  if (total <= kBlobCacheBytes / 2) __atomic_store_n(&g_blob_marks, 0, __ATOMIC_RELAXED);
  pthread_mutex_lock(&g_blob_lock);
  for (;;) {
    while (!g_blob_jobs) pthread_cond_wait(&g_blob_wake, &g_blob_lock);
    struct blob_job* job = g_blob_jobs;
    pthread_mutex_unlock(&g_blob_lock);
    if (job->size) blob_store(job->path, job->value, job->size);
    else if (__atomic_load_n(&g_blob_marks, __ATOMIC_RELAXED)) utimensat(AT_FDCWD, job->path, NULL, 0);
    pthread_mutex_lock(&g_blob_lock);
    if ((g_blob_jobs = job->next) == NULL) g_blob_last = &g_blob_jobs;
    free(job);
  }
}

BRIDGE_EXPORT int blox7_egl_has_extension(void* display, const char* name) {
  static void* (BRIDGE_MS *egl_proc)(const char*);
  if (!egl_proc) egl_proc = (void* (BRIDGE_MS*)(const char*))real("SDL_EGL_GetProcAddress");
  const char* (BRIDGE_MS *query)(void*, int) =
      egl_proc ? (const char* (BRIDGE_MS*)(void*, int))egl_proc("eglQueryString") : NULL;
  const char* extensions = display && query ? query(display, 0x3055) : NULL;
  const size_t length = strlen(name);
  for (const char* at = extensions; at && (at = strstr(at, name)) != NULL; at += length)
    if ((at == extensions || at[-1] == ' ') && (at[length] == ' ' || at[length] == '\0')) return 1;
  return 0;
}

BRIDGE_EXPORT int blox7_angle_blob_cache(const char* dir) {
  static void* (BRIDGE_MS *current_display)(void);
  static void* (BRIDGE_MS *egl_proc)(const char*);
  if (!current_display) current_display = (void* (BRIDGE_MS*)(void))real("SDL_EGL_GetCurrentDisplay");
  if (!egl_proc) egl_proc = (void* (BRIDGE_MS*)(const char*))real("SDL_EGL_GetProcAddress");
  if (!dir || strlen(dir) >= sizeof g_blob_dir || !current_display || !egl_proc) return 0;
  void* display = current_display();
  const char* (BRIDGE_MS *query)(void*, int) = (const char* (BRIDGE_MS*)(void*, int))egl_proc("eglQueryString");
  void (BRIDGE_MS *set_funcs)(void*, blob_set_fn, blob_get_fn) =
      (void (BRIDGE_MS*)(void*, blob_set_fn, blob_get_fn))egl_proc("eglSetBlobCacheFuncsANDROID");
  const char* extensions = display && query ? query(display, 0x3055) : NULL;
  if (!set_funcs || !extensions || !strstr(extensions, "EGL_ANDROID_blob_cache")) return 0;
  char partial[sizeof g_blob_dir];
  for (size_t i = 1; dir[i - 1]; i++) {
    if (dir[i] == '/' || dir[i] == '\0') {
      memcpy(partial, dir, i);
      partial[i] = '\0';
      mkdir(partial, 0755);
    }
  }
  struct stat st;
  if (stat(dir, &st) != 0 || !S_ISDIR(st.st_mode)) return 0;
  if (!g_blob_keeper) {
    char* later = strdup(dir);
    pthread_t keeper;
    __atomic_store_n(&g_blob_marks, 1, __ATOMIC_RELAXED);
    if (later && pthread_create(&keeper, NULL, blob_keeper, later) == 0) {
      pthread_detach(keeper);
      g_blob_keeper = 1;
    } else {
      __atomic_store_n(&g_blob_marks, 0, __ATOMIC_RELAXED);
      free(later);
      blob_trim(dir, kBlobCacheBytes);
    }
  }
  snprintf(g_blob_dir, sizeof g_blob_dir, "%s", dir);
  g_blob_since = time(NULL);
  set_funcs(display, blob_set, blob_get);
  return 1;
}

enum { kModulePin = 0x1, kModuleUnchangedRefcount = 0x2, kModuleFromAddress = 0x4 };
enum {
  kPeHeaderAt = 0x3c,
  kOptionalHeaderAt = 24,
  kDebugDirectoryAt = kOptionalHeaderAt + 112 + 6 * 8,
  kDebugEntryBytes = 28,
  kDebugTypeAt = 12,
  kDebugDataAt = 20,
  kCodeViewEntry = 2,
};

static void* angle_module(void) {
  void* kernel = __w32_pe_open("kernel32.dll");
  int (BRIDGE_MS *get_module)(unsigned, const void*, void**) =
      kernel ? (int (BRIDGE_MS*)(unsigned, const void*, void**))__w32_pe_symbol(kernel, "GetModuleHandleExW") : NULL;
  void* gles = lookup_gl("glGetString");
  void* module = NULL;
  return get_module && gles && get_module(kModuleUnchangedRefcount | kModuleFromAddress, gles, &module) ? module : NULL;
}

BRIDGE_EXPORT int blox7_angle_build(SDL_Window* window, char* out, size_t capacity) {
  static void* (BRIDGE_MS *egl_proc)(const char*);
  static void* (BRIDGE_MS *current_display)(void);
  static void* (BRIDGE_MS *window_surface)(SDL_Window*);
  if (!egl_proc) egl_proc = (void* (BRIDGE_MS*)(const char*))real("SDL_EGL_GetProcAddress");
  if (!current_display) current_display = (void* (BRIDGE_MS*)(void))real("SDL_EGL_GetCurrentDisplay");
  if (!window_surface) window_surface = (void* (BRIDGE_MS*)(SDL_Window*))real("SDL_EGL_GetWindowSurface");
  const unsigned char* base = angle_module();
  if (!base) return 0;
  uint32_t header = 0, directory = 0, bytes = 0;
  uint16_t magic = 0;
  memcpy(&header, base + kPeHeaderAt, 4);
  memcpy(&magic, base + header + kOptionalHeaderAt, 2);
  if (memcmp(base + header, "PE\0\0", 4) != 0 || magic != 0x20b) return 0;
  memcpy(&directory, base + header + kDebugDirectoryAt, 4);
  memcpy(&bytes, base + header + kDebugDirectoryAt + 4, 4);
  for (uint32_t at = 0; directory && at + kDebugEntryBytes <= bytes; at += kDebugEntryBytes) {
    uint32_t type = 0, data = 0;
    memcpy(&type, base + directory + at + kDebugTypeAt, 4);
    memcpy(&data, base + directory + at + kDebugDataAt, 4);
    if (type != kCodeViewEntry || !data || memcmp(base + data, "RSDS", 4) != 0) continue;
    const unsigned char* id = base + data + 4;
    int (BRIDGE_MS *query)(void*, void*, int, int*) =
        egl_proc ? (int (BRIDGE_MS*)(void*, void*, int, int*))egl_proc("eglQuerySurface") : NULL;
    int behavior = 0;
    const int queried = query && current_display && window_surface &&
                        query(current_display(), window_surface(window), 0x3093, &behavior);
    snprintf(out, capacity, "%02x%02x%02x%02x%02x%02x%02x%02x, %s model", id[0], id[1], id[2], id[3], id[4], id[5],
             id[6], id[7], !queried ? "unknown" : behavior == 0x3095 ? "flip" : "copy");
    return 1;
  }
  return 0;
}

BRIDGE_EXPORT int blox7_angle_report(char* out, size_t capacity) {
  void* module = angle_module();
  int (BRIDGE_MS *report)(char*, size_t) =
      module ? (int (BRIDGE_MS*)(char*, size_t))__w32_pe_symbol(module, "blox7_angle_report") : NULL;
  return report && capacity && report(out, capacity) > 0;
}

BRIDGE_EXPORT int blox7_gl_program_cache(const char* dir) { return gles_program_cache(dir); }

BRIDGE_EXPORT bool SDL_Vulkan_LoadLibrary(const char* path) {
  static bool (BRIDGE_MS *load_library)(const char*);
  if (!load_library) load_library = (bool (BRIDGE_MS*)(const char*))real("SDL_Vulkan_LoadLibrary");
  char windows[1024];
  return load_library(windows_path(path, windows, sizeof windows));
}

static void pin_vulkan_loader(void* loader) {
  static int pinned;
  if (__atomic_load_n(&pinned, __ATOMIC_ACQUIRE)) return;
  void* kernel = __w32_pe_open("kernel32.dll");
  int (BRIDGE_MS *get_module)(unsigned, const void*, void**) =
      kernel ? (int (BRIDGE_MS*)(unsigned, const void*, void**))__w32_pe_symbol(kernel, "GetModuleHandleExW") : NULL;
  void* module = NULL;
  if (get_module && get_module(kModulePin | kModuleFromAddress, loader, &module))
    __atomic_store_n(&pinned, 1, __ATOMIC_RELEASE);
}

BRIDGE_EXPORT SDL_FunctionPointer SDL_Vulkan_GetVkGetInstanceProcAddr(void) {
  static void* (BRIDGE_MS *get_proc)(void);
  if (!get_proc) get_proc = (void* (BRIDGE_MS*)(void))real("SDL_Vulkan_GetVkGetInstanceProcAddr");
  void* loader = get_proc();
  if (loader) pin_vulkan_loader(loader);
  return loader ? (SDL_FunctionPointer)vkb_install(loader) : NULL;
}

BRIDGE_EXPORT PFN_vkGetInstanceProcAddr blox7_vulkan_loader(void) {
  void* loader = __w32_pe_symbol(__w32_pe_open("vulkan-1.dll"), "vkGetInstanceProcAddr");
  if (loader) pin_vulkan_loader(loader);
  return loader ? (PFN_vkGetInstanceProcAddr)vkb_install(loader) : NULL;
}

BRIDGE_EXPORT void blox7_vulkan_without_reshade(void) {
  int (BRIDGE_MS *set)(const char*, const char*) = (int (BRIDGE_MS*)(const char*, const char*))__w32_pe_symbol(
      __w32_pe_open("kernel32.dll"), "SetEnvironmentVariableA");
  if (set) set("DISABLE_VK_LAYER_reshade_1", "1");
}

BRIDGE_EXPORT int blox7_reshade_loaded(void) {
  typedef int (BRIDGE_MS *enum_modules)(void*, void**, unsigned, unsigned*);
  enum_modules list = (enum_modules)__w32_pe_symbol(__w32_pe_open("kernel32.dll"), "K32EnumProcessModules");
  if (!list) list = (enum_modules)__w32_pe_symbol(__w32_pe_open("psapi.dll"), "EnumProcessModules");
  void* modules[1024];
  unsigned bytes = 0;
  if (!list || !list((void*)-1, modules, sizeof modules, &bytes)) return 0;
  if (bytes > sizeof modules) bytes = sizeof modules;
  for (unsigned i = 0; i < bytes / sizeof *modules; ++i)
    if (__w32_pe_symbol(modules[i], "ReShadeVersion")) return 1;
  return 0;
}

BRIDGE_EXPORT bool SDL_Vulkan_CreateSurface(SDL_Window* window, VkInstance instance,
                                            const struct VkAllocationCallbacks* allocator, VkSurfaceKHR* surface) {
  static bool (BRIDGE_MS *create)(SDL_Window*, VkInstance, const struct VkAllocationCallbacks*, VkSurfaceKHR*);
  if (!create)
    create = (bool (BRIDGE_MS*)(SDL_Window*, VkInstance, const struct VkAllocationCallbacks*, VkSurfaceKHR*))real(
        "SDL_Vulkan_CreateSurface");
  return create(window, instance, vkb_allocator(allocator), surface);
}

#ifdef BLOX7_VK_LOSE_SURFACE
void vkb_test_surface_destroyed(VkSurfaceKHR surface);
#endif

BRIDGE_EXPORT void SDL_Vulkan_DestroySurface(VkInstance instance, VkSurfaceKHR surface,
                                             const struct VkAllocationCallbacks* allocator) {
  static void (BRIDGE_MS *destroy)(VkInstance, VkSurfaceKHR, const struct VkAllocationCallbacks*);
  if (!destroy)
    destroy = (void (BRIDGE_MS*)(VkInstance, VkSurfaceKHR, const struct VkAllocationCallbacks*))real(
        "SDL_Vulkan_DestroySurface");
#ifdef BLOX7_VK_LOSE_SURFACE
  vkb_test_surface_destroyed(surface);
#endif
  destroy(instance, surface, vkb_allocator(allocator));
}
