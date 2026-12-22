#define GL_GLEXT_PROTOTYPES 1
#include <GLES3/gl32.h>
#include <GLES2/gl2ext.h>
#include <dirent.h>
#include <fcntl.h>
#include <pthread.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "bridge_common.h"

// mesa refuses roblox's uint * int array indexes, android drivers don't care. so we cast

static size_t scaled_index(const char* s, const char* end) {
  if (s >= end || *s != '(') return 0;
  int depth = 0;
  const char* p = s;
  for (; p < end; p++) {
    if (*p == '(') depth++;
    else if (*p == ')' && --depth == 0) break;
    else if (*p == '[' || *p == ']' || *p == ';' || *p == '\n') return 0;
  }
  if (p >= end) return 0;
  const size_t length = (size_t)(p - s) + 1;
  const char* q = p + 1;
  int numbers = 0;
  for (const char* op = "*+"; *op; op++) {
    while (q < end && *q == ' ') q++;
    if (q >= end || *q != *op) return 0;
    q++;
    while (q < end && *q == ' ') q++;
    if (q >= end || *q < '0' || *q > '9') return 0;
    while (q < end && *q >= '0' && *q <= '9') q++;
    numbers++;
  }
  while (q < end && *q == ' ') q++;
  return numbers == 2 && q < end && *q == ']' ? length : 0;
}

static int g_unit_depth;
static const char kDepthWrite[] = "gl_FragDepth = ";
static const char kDepthUnit[] = ") * 2.0 - 1.0";
enum { kDepthWriteSize = sizeof kDepthWrite - 1, kDepthUnitSize = sizeof kDepthUnit - 1 };

static size_t halved_depth(const char* s, const char* end) {
  if (!g_unit_depth || end - s < kDepthWriteSize || memcmp(s, kDepthWrite, kDepthWriteSize) != 0) return 0;
  s += kDepthWriteSize;
  const char* stop = memchr(s, ';', (size_t)(end - s));
  if (!stop || stop - s < 3 || (memcmp(s, "0.5", 3) != 0 && memcmp(stop - 3, "0.5", 3) != 0)) return 0;
  return (size_t)(stop - s);
}

static char* put(char* out, const char* text, size_t n) { return (char*)memcpy(out, text, n) + n; }

static int g_prog_on;
static void prog_source(GLuint shader, GLsizei count, const GLchar* const* strings, const GLint* lengths);
static void prog_compiled(GLuint shader);

void gles_shader_source(void (BRIDGE_MS* real)(GLuint, GLsizei, const GLchar* const*, const GLint*), GLuint shader,
                        GLsizei count, const GLchar* const* strings, const GLint* lengths) {
  if (count < 1 || strings == NULL) {
    if (g_prog_on) prog_source(shader, count, strings, lengths);
    real(shader, count, strings, lengths);
    return;
  }
  size_t total = 0, extra = 0;
  for (GLsizei i = 0; i < count; i++) {
    const size_t n = strings[i] ? (lengths && lengths[i] >= 0 ? (size_t)lengths[i] : strlen(strings[i])) : 0;
    const char* s = strings[i];
    for (size_t k = 0; k + 1 < n; k++) {
      if (s[k] == '[' && s[k + 1] == '(' && scaled_index(s + k + 1, s + n)) extra += 3;
      else if (s[k] == 'g' && halved_depth(s + k, s + n)) extra += 1 + kDepthUnitSize;
    }
    total += n;
  }
  char* source = extra ? malloc(total + extra + 1) : NULL;
  if (source == NULL) {
    if (g_prog_on) prog_source(shader, count, strings, lengths);
    real(shader, count, strings, lengths);
    return;
  }
  char* out = source;
  for (GLsizei i = 0; i < count; i++) {
    const size_t n = strings[i] ? (lengths && lengths[i] >= 0 ? (size_t)lengths[i] : strlen(strings[i])) : 0;
    const char* s = strings[i];
    for (size_t k = 0; k < n; k++) {
      const size_t depth = s[k] == 'g' ? halved_depth(s + k, s + n) : 0;
      if (depth) {
        out = put(put(out, kDepthWrite, kDepthWriteSize), "(", 1);
        out = put(put(out, s + k + kDepthWriteSize, depth), kDepthUnit, kDepthUnitSize);
        k += kDepthWriteSize + depth - 1;
        continue;
      }
      *out++ = s[k];
      if (s[k] == '[' && k + 1 < n && s[k + 1] == '(' && scaled_index(s + k + 1, s + n)) out = put(out, "int", 3);
    }
  }
  *out = '\0';
  const GLchar* rewritten = source;
  if (g_prog_on) prog_source(shader, 1, &rewritten, NULL);
  real(shader, 1, &rewritten, NULL);
  free(source);
}

enum {
  kCallCompileShader = 0x7f001, kCallLinkProgram, kCallBufferData, kCallBufferSubData, kCallMapBufferRange,
  kCallUnmapBuffer, kCallClientWaitSync, kCallFinish, kCallFlush, kCallReadPixels, kCallCopyImage, kCallProgramHit,
  kCallProgramMiss, kCallProgramRefused,
};

static const char* call_name(GLenum code) {
  static const char* const names[] = {"glCompileShader", "glLinkProgram", "glBufferData", "glBufferSubData",
                                      "glMapBufferRange", "glUnmapBuffer", "glClientWaitSync", "glFinish", "glFlush",
                                      "glReadPixels", "glCopyImageSubData", "program cache hit", "program cache miss",
                                      "program cache refused"};
  return code >= kCallCompileShader && code <= kCallProgramRefused ? names[code - kCallCompileShader] : NULL;
}

static int tex_stats_enabled(void);
static unsigned long long tex_now_ns(void);
static void tex_note(GLenum format, unsigned long long bytes, unsigned long long start_ns);

void gles_compile_shader(void (BRIDGE_MS* real)(GLuint), GLuint shader) {
  const unsigned long long start = tex_stats_enabled() ? tex_now_ns() : 0;
  if (g_prog_on) prog_compiled(shader);
  real(shader);
  if (start) tex_note(kCallCompileShader, 0, start);
  static int enabled = -1;
  if (enabled < 0) enabled = getenv("BLOX7_GL_SHADER_ERRORS") != NULL;
  if (!enabled) return;
  GLint status = GL_TRUE, length = 0;
  glGetShaderiv(shader, GL_COMPILE_STATUS, &status);
  if (status == GL_TRUE) return;
  glGetShaderiv(shader, GL_SHADER_SOURCE_LENGTH, &length);
  char* source = length > 0 ? malloc((size_t)length) : NULL;
  if (!source) return;
  glGetShaderSource(shader, length, NULL, source);
  fprintf(stderr, "[gles] shader %u does not compile; its source:\n", shader);
  int line = 1;
  for (char* p = source; *p;) {
    char* end = strchr(p, '\n');
    if (end) *end = '\0';
    fprintf(stderr, "[gles] %4d  %s\n", line++, p);
    if (!end) break;
    p = end + 1;
  }
  free(source);
}


struct tex_stat {
  GLenum format;
  unsigned count;
  unsigned long long bytes, ns, max_ns;
};
static struct tex_stat g_tex_stats[24];
static unsigned long long g_tex_window_ns;
static volatile int g_tex_lock;
static int g_tex_nested;

static int tex_stats_enabled(void) {
  static int enabled = -1;
  if (enabled < 0) enabled = getenv("BLOX7_GL_STATS") != NULL;
  return enabled;
}



static unsigned long long tex_now_ns(void) {
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return (unsigned long long)ts.tv_sec * 1000000000ull + (unsigned long long)ts.tv_nsec;
}

static void tex_note(GLenum format, unsigned long long bytes, unsigned long long start_ns) {
  const unsigned long long end_ns = tex_now_ns(), ns = end_ns - start_ns;
  while (__atomic_exchange_n(&g_tex_lock, 1, __ATOMIC_ACQUIRE)) {
  }
  if (g_tex_window_ns == 0) g_tex_window_ns = end_ns;
  int i = 0;
  while (i < 24 && g_tex_stats[i].count && g_tex_stats[i].format != format) i++;
  if (i < 24) {
    struct tex_stat* s = &g_tex_stats[i];
    s->format = format;
    s->count++;
    s->bytes += bytes;
    s->ns += ns;
    if (ns > s->max_ns) s->max_ns = ns;
  }
  if (end_ns - g_tex_window_ns >= 5000000000ull) {
    for (int k = 0; k < 24 && g_tex_stats[k].count; k++) {
      const struct tex_stat* s = &g_tex_stats[k];
      if (call_name(s->format)) {
        fprintf(stderr, "[gl-call] %s: %u calls, %.1f MB, %.1f ms, longest %.2f ms\n", call_name(s->format), s->count,
                (double)s->bytes / 1048576.0, (double)s->ns / 1e6, (double)s->max_ns / 1e6);
      } else {
        fprintf(stderr, "[gl-tex] format 0x%04x: %u uploads, %.1f MB, %.1f ms in the driver, longest %.2f ms\n",
                s->format, s->count, (double)s->bytes / 1048576.0, (double)s->ns / 1e6, (double)s->max_ns / 1e6);
      }
    }
    memset(g_tex_stats, 0, sizeof g_tex_stats);
    g_tex_window_ns = end_ns;
  }
  __atomic_store_n(&g_tex_lock, 0, __ATOMIC_RELEASE);
}

static unsigned long long tex_pixel_bytes(GLenum format, GLenum type) {
  unsigned components = format == GL_RGBA || format == GL_RGBA_INTEGER ? 4 : format == GL_RGB || format == GL_RGB_INTEGER ? 3
                      : format == GL_RG || format == GL_RG_INTEGER ? 2 : 1;
  switch (type) {
    case GL_UNSIGNED_SHORT_5_6_5: case GL_UNSIGNED_SHORT_4_4_4_4: case GL_UNSIGNED_SHORT_5_5_5_1: return 2;
    case GL_UNSIGNED_INT_2_10_10_10_REV: case GL_UNSIGNED_INT_10F_11F_11F_REV: case GL_UNSIGNED_INT_5_9_9_9_REV:
    case GL_UNSIGNED_INT_24_8: return 4;
    case GL_HALF_FLOAT: case GL_SHORT: case GL_UNSIGNED_SHORT: return components * 2ull;
    case GL_FLOAT: case GL_INT: case GL_UNSIGNED_INT: return components * 4ull;
    default: return components;
  }
}

static size_t g_etc_live;
static GLuint bound_texture(GLenum target);
static void etc_set(GLuint name, GLenum format);
static void copy_track_image(GLenum target, GLint level, GLenum format, GLenum storage, GLsizei w, GLsizei h, GLsizei d);
static void copy_track_storage(GLenum target, GLsizei levels, GLenum format, GLenum storage, GLsizei w, GLsizei h,
                               GLsizei d);

static int copy_emulating(void);

static GLenum sized_format(GLint internal, GLenum type) {
  if (internal == GL_RGBA)
    return type == GL_UNSIGNED_BYTE ? GL_RGBA8 : type == GL_UNSIGNED_SHORT_4_4_4_4 ? GL_RGBA4
         : type == GL_UNSIGNED_SHORT_5_5_5_1 ? GL_RGB5_A1 : GL_RGBA;
  if (internal == GL_RGB) return type == GL_UNSIGNED_BYTE ? GL_RGB8 : type == GL_UNSIGNED_SHORT_5_6_5 ? GL_RGB565 : GL_RGB;
  return (GLenum)internal;
}

void gles_tex_image_2d(void (BRIDGE_MS* real)(GLenum, GLint, GLint, GLsizei, GLsizei, GLint, GLenum, GLenum, const void*),
                       GLenum target, GLint level, GLint internal, GLsizei w, GLsizei h, GLint border, GLenum format,
                       GLenum type, const void* pixels) {
  if (g_etc_live && !g_tex_nested) etc_set(bound_texture(target), 0);
  if (copy_emulating()) copy_track_image(target, level, sized_format(internal, type), 0, w, h, 1);
  if (!tex_stats_enabled() || !pixels || g_tex_nested) {
    real(target, level, internal, w, h, border, format, type, pixels);
    return;
  }
  const unsigned long long start = tex_now_ns();
  real(target, level, internal, w, h, border, format, type, pixels);
  tex_note((GLenum)internal, (unsigned long long)w * (unsigned long long)h * tex_pixel_bytes(format, type), start);
}

void gles_tex_image_3d(void (BRIDGE_MS* real)(GLenum, GLint, GLint, GLsizei, GLsizei, GLsizei, GLint, GLenum, GLenum,
                                               const void*),
                       GLenum target, GLint level, GLint internal, GLsizei w, GLsizei h, GLsizei d, GLint border,
                       GLenum format, GLenum type, const void* pixels) {
  if (g_etc_live && !g_tex_nested) etc_set(bound_texture(target), 0);
  if (copy_emulating()) copy_track_image(target, level, sized_format(internal, type), 0, w, h, d);
  real(target, level, internal, w, h, d, border, format, type, pixels);
}

void gles_tex_image_3d_oes(void (BRIDGE_MS* real)(GLenum, GLint, GLenum, GLsizei, GLsizei, GLsizei, GLint, GLenum, GLenum,
                                                   const void*),
                           GLenum target, GLint level, GLenum internal, GLsizei w, GLsizei h, GLsizei d, GLint border,
                           GLenum format, GLenum type, const void* pixels) {
  if (g_etc_live && !g_tex_nested) etc_set(bound_texture(target), 0);
  if (copy_emulating()) copy_track_image(target, level, sized_format((GLint)internal, type), 0, w, h, d);
  real(target, level, internal, w, h, d, border, format, type, pixels);
}

void gles_copy_tex_image_2d(void (BRIDGE_MS* real)(GLenum, GLint, GLenum, GLint, GLint, GLsizei, GLsizei, GLint),
                            GLenum target, GLint level, GLenum internal, GLint x, GLint y, GLsizei w, GLsizei h,
                            GLint border) {
  if (g_etc_live) etc_set(bound_texture(target), 0);
  copy_track_image(target, level, internal, 0, w, h, 1);
  real(target, level, internal, x, y, w, h, border);
}

void gles_tex_sub_image_2d(void (BRIDGE_MS* real)(GLenum, GLint, GLint, GLint, GLsizei, GLsizei, GLenum, GLenum, const void*),
                           GLenum target, GLint level, GLint x, GLint y, GLsizei w, GLsizei h, GLenum format, GLenum type,
                           const void* pixels) {
  if (!tex_stats_enabled() || g_tex_nested) {
    real(target, level, x, y, w, h, format, type, pixels);
    return;
  }
  const unsigned long long start = tex_now_ns();
  real(target, level, x, y, w, h, format, type, pixels);
  tex_note(format | 0x10000u, (unsigned long long)w * (unsigned long long)h * tex_pixel_bytes(format, type), start);
}

// vmware has no etc2 so mesa decodes it texel by texel on the render thread. 4 threads go brrr

GLenum gles_etc_storage_format(GLenum format, int* decoder);
int gles_etc_strip_rows(int w, int h, int layers);
int gles_etc_reserve(int w, int h, int layers);
void* gles_etc_decode(int decoder, const void* data, size_t size, int w, int h, int layers, int row, int rows);


struct unpack_state {
  GLint alignment, row_length, image_height, skip_rows, skip_pixels, skip_images, buffer;
};

static void unpack_tight(struct unpack_state* s) {
  glGetIntegerv(GL_UNPACK_ALIGNMENT, &s->alignment);
  glGetIntegerv(GL_UNPACK_ROW_LENGTH, &s->row_length);
  glGetIntegerv(GL_UNPACK_IMAGE_HEIGHT, &s->image_height);
  glGetIntegerv(GL_UNPACK_SKIP_ROWS, &s->skip_rows);
  glGetIntegerv(GL_UNPACK_SKIP_PIXELS, &s->skip_pixels);
  glGetIntegerv(GL_UNPACK_SKIP_IMAGES, &s->skip_images);
  glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
  glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
  glPixelStorei(GL_UNPACK_IMAGE_HEIGHT, 0);
  glPixelStorei(GL_UNPACK_SKIP_ROWS, 0);
  glPixelStorei(GL_UNPACK_SKIP_PIXELS, 0);
  glPixelStorei(GL_UNPACK_SKIP_IMAGES, 0);
  if (s->buffer) glBindBuffer(GL_PIXEL_UNPACK_BUFFER, 0);
}

static void unpack_restore(const struct unpack_state* s) {
  glPixelStorei(GL_UNPACK_ALIGNMENT, s->alignment);
  glPixelStorei(GL_UNPACK_ROW_LENGTH, s->row_length);
  glPixelStorei(GL_UNPACK_IMAGE_HEIGHT, s->image_height);
  glPixelStorei(GL_UNPACK_SKIP_ROWS, s->skip_rows);
  glPixelStorei(GL_UNPACK_SKIP_PIXELS, s->skip_pixels);
  glPixelStorei(GL_UNPACK_SKIP_IMAGES, s->skip_images);
  if (s->buffer) glBindBuffer(GL_PIXEL_UNPACK_BUFFER, (GLuint)s->buffer);
}

struct etc_entry {
  GLuint name;
  GLenum format;
};

static struct etc_entry* g_etc_tex;
static size_t g_etc_cap, g_etc_used, g_etc_live;

static GLenum texture_binding(GLenum target) {
  switch (target) {
    case GL_TEXTURE_2D: return GL_TEXTURE_BINDING_2D;
    case GL_TEXTURE_3D: return GL_TEXTURE_BINDING_3D;
    case GL_TEXTURE_2D_ARRAY: return GL_TEXTURE_BINDING_2D_ARRAY;
    case GL_TEXTURE_CUBE_MAP_ARRAY: return GL_TEXTURE_BINDING_CUBE_MAP_ARRAY;
    case GL_TEXTURE_CUBE_MAP:
    case GL_TEXTURE_CUBE_MAP_POSITIVE_X:
    case GL_TEXTURE_CUBE_MAP_NEGATIVE_X:
    case GL_TEXTURE_CUBE_MAP_POSITIVE_Y:
    case GL_TEXTURE_CUBE_MAP_NEGATIVE_Y:
    case GL_TEXTURE_CUBE_MAP_POSITIVE_Z:
    case GL_TEXTURE_CUBE_MAP_NEGATIVE_Z: return GL_TEXTURE_BINDING_CUBE_MAP;
    default: return 0;
  }
}

static GLuint bound_texture(GLenum target) {
  const GLenum binding = texture_binding(target);
  GLint name = 0;
  if (binding) glGetIntegerv(binding, &name);
  return (GLuint)name;
}

static size_t etc_slot(GLuint name) {
  size_t i = ((size_t)name * 2654435761u) & (g_etc_cap - 1);
  while (g_etc_tex[i].name && g_etc_tex[i].name != name) i = (i + 1) & (g_etc_cap - 1);
  return i;
}

static GLenum etc_format_of(GLuint name) {
  if (!name || !g_etc_live) return 0;
  return g_etc_tex[etc_slot(name)].format;
}

static void etc_set(GLuint name, GLenum format) {
  if (!name || (!format && !g_etc_live)) return;
  if ((g_etc_used + 1) * 2 > g_etc_cap) {
    const size_t old_cap = g_etc_cap;
    struct etc_entry* old = g_etc_tex;
    const size_t cap = old_cap ? old_cap * 2 : 256;
    struct etc_entry* table = calloc(cap, sizeof *table);
    if (!table) return;
    g_etc_tex = table;
    g_etc_cap = cap;
    g_etc_used = g_etc_live = 0;
    for (size_t i = 0; i < old_cap; i++)
      if (old[i].name && old[i].format) {
        g_etc_tex[etc_slot(old[i].name)] = old[i];
        g_etc_used++;
        g_etc_live++;
      }
    free(old);
  }
  struct etc_entry* e = &g_etc_tex[etc_slot(name)];
  if (!e->name) {
    if (!format) return;
    e->name = name;
    g_etc_used++;
  }
  if (e->format && !format) g_etc_live--;
  if (!e->format && format) g_etc_live++;
  e->format = format;
}

static void raise_invalid_value(void) { glLineWidth(0.0f); }

static void raise_invalid_operation(void) {
  GLint active = 0;
  glGetIntegerv(GL_TRANSFORM_FEEDBACK_ACTIVE, &active);
  if (active) glBeginTransformFeedback(GL_POINTS);
  else glEndTransformFeedback();
}

static int etc_block_bytes(GLenum format) {
  return format == GL_COMPRESSED_RGBA8_ETC2_EAC || format == GL_COMPRESSED_SRGB8_ALPHA8_ETC2_EAC ? 16 : 8;
}

static int etc_size_valid(GLenum format, GLsizei w, GLsizei h, GLsizei d, GLsizei size) {
  if (w < 0 || h < 0 || d < 0 || size < 0) return 0;
  return (long long)((w + 3) / 4) * ((h + 3) / 4) * d * etc_block_bytes(format) == (long long)size;
}

static int etc_source_valid(const void* data, GLsizei size) {
  GLint buffer = 0;
  glGetIntegerv(GL_PIXEL_UNPACK_BUFFER_BINDING, &buffer);
  if (!buffer) return 1;
  GLint mapped = 0;
  GLint64 length = 0;
  glGetBufferParameteriv(GL_PIXEL_UNPACK_BUFFER, GL_BUFFER_MAPPED, &mapped);
  glGetBufferParameteri64v(GL_PIXEL_UNPACK_BUFFER, GL_BUFFER_SIZE, &length);
  return !mapped && (long long)(uintptr_t)data + size <= length;
}

static int etc_sub_valid(GLenum target, GLenum format, GLsizei w, GLsizei h, GLsizei d, GLsizei size, const void* data,
                         int* use_driver) {
  *use_driver = 0;
  if (etc_format_of(bound_texture(target)) != format || !etc_source_valid(data, size)) {
    *use_driver = 1;
    return 0;
  }
  if (!etc_size_valid(format, w, h, d, size)) {
    raise_invalid_value();
    return 0;
  }
  return 1;
}

struct etc_upload {
  struct unpack_state unpack;
  const void* source;
  int decoder;
  GLsizei size, w, h, d;
};

static int etc_begin(struct etc_upload* u, int decoder, const void* data, GLsizei size, GLsizei w, GLsizei h, GLsizei d,
                     int empty_ok) {
  u->unpack.buffer = 0;
  glGetIntegerv(GL_PIXEL_UNPACK_BUFFER_BINDING, &u->unpack.buffer);
  u->decoder = decoder;
  u->size = size;
  u->w = w;
  u->h = h;
  u->d = d;
  u->source = u->unpack.buffer
                  ? glMapBufferRange(GL_PIXEL_UNPACK_BUFFER, (GLintptr)(uintptr_t)data, size, GL_MAP_READ_BIT)
                  : data;
  if (!u->source && (u->unpack.buffer || !empty_ok)) return 0;
  if (u->source && !gles_etc_reserve(w, h, d)) {
    if (u->unpack.buffer) glUnmapBuffer(GL_PIXEL_UNPACK_BUFFER);
    return 0;
  }
  unpack_tight(&u->unpack);
  g_tex_nested = 1;
  return 1;
}

static void etc_put(const struct etc_upload* u, GLenum target, GLint level, GLint x, GLint y, GLint z, int volume) {
  const GLsizei strip = gles_etc_strip_rows(u->w, u->h, u->d);
  if (!u->source || strip <= 0) return;
  const int stats = tex_stats_enabled() && !u->unpack.buffer;
  unsigned long long decode_ns = 0;
  for (GLsizei row = 0; row < u->h; row += strip) {
    const GLsizei rows = u->h - row < strip ? u->h - row : strip;
    const unsigned long long decode_start = stats ? tex_now_ns() : 0;
    const void* texels = gles_etc_decode(u->decoder, u->source, (size_t)u->size, u->w, u->h, u->d, row, rows);
    if (stats) decode_ns += tex_now_ns() - decode_start;
    if (!texels) break;
    if (volume) glTexSubImage3D(target, level, x, y + row, z, u->w, rows, u->d, GL_RGBA, GL_UNSIGNED_BYTE, texels);
    else glTexSubImage2D(target, level, x, y + row, u->w, rows, GL_RGBA, GL_UNSIGNED_BYTE, texels);
  }
  if (stats) tex_note((GLenum)u->decoder | 0x60000u, (unsigned long long)u->size, tex_now_ns() - decode_ns);
}

static void etc_end(const struct etc_upload* u) {
  g_tex_nested = 0;
  unpack_restore(&u->unpack);
  if (u->unpack.buffer) glUnmapBuffer(GL_PIXEL_UNPACK_BUFFER);
}

void gles_compressed_tex_image_2d(void (BRIDGE_MS* real)(GLenum, GLint, GLenum, GLsizei, GLsizei, GLint, GLsizei, const void*),
                                  GLenum target, GLint level, GLenum internal, GLsizei w, GLsizei h, GLint border,
                                  GLsizei size, const void* data) {
  const unsigned long long start = tex_stats_enabled() ? tex_now_ns() : 0;
  int decoder;
  const GLenum storage = gles_etc_storage_format(internal, &decoder);
  struct etc_upload u;
  if (storage && etc_size_valid(internal, w, h, 1, size) && etc_source_valid(data, size) &&
      etc_begin(&u, decoder, data, size, w, h, 1, 1)) {
    glTexImage2D(target, level, (GLint)storage, w, h, border, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
    etc_put(&u, target, level, 0, 0, 0, 0);
    etc_end(&u);
    etc_set(bound_texture(target), internal);
    copy_track_image(target, level, internal, storage, w, h, 1);
    if (start) tex_note(internal | 0x40000u, (unsigned long long)size, start);
    return;
  }
  if (!storage && g_etc_live) etc_set(bound_texture(target), 0);
  copy_track_image(target, level, internal, 0, w, h, 1);
  real(target, level, internal, w, h, border, size, data);
  if (start) tex_note(internal, (unsigned long long)size, start);
}

void gles_compressed_tex_sub_image_2d(void (BRIDGE_MS* real)(GLenum, GLint, GLint, GLint, GLsizei, GLsizei, GLenum, GLsizei,
                                                              const void*),
                                      GLenum target, GLint level, GLint x, GLint y, GLsizei w, GLsizei h, GLenum format,
                                      GLsizei size, const void* data) {
  const unsigned long long start = tex_stats_enabled() ? tex_now_ns() : 0;
  int decoder;
  int use_driver = 1;
  if (gles_etc_storage_format(format, &decoder) && !etc_sub_valid(target, format, w, h, 1, size, data, &use_driver) &&
      !use_driver)
    return;
  struct etc_upload u;
  if (!use_driver && etc_begin(&u, decoder, data, size, w, h, 1, 0)) {
    etc_put(&u, target, level, x, y, 0, 0);
    etc_end(&u);
    if (start) tex_note(format | 0x40000u, (unsigned long long)size, start);
    return;
  }
  real(target, level, x, y, w, h, format, size, data);
  if (start) tex_note(format, (unsigned long long)size, start);
}

void gles_compressed_tex_image_3d(void (BRIDGE_MS* real)(GLenum, GLint, GLenum, GLsizei, GLsizei, GLsizei, GLint, GLsizei,
                                                          const void*),
                                  GLenum target, GLint level, GLenum internal, GLsizei w, GLsizei h, GLsizei d,
                                  GLint border, GLsizei size, const void* data) {
  const unsigned long long start = tex_stats_enabled() ? tex_now_ns() : 0;
  int decoder;
  const GLenum storage = gles_etc_storage_format(internal, &decoder);
  struct etc_upload u;
  if (storage && d > 0 && etc_size_valid(internal, w, h, d, size) && etc_source_valid(data, size) &&
      etc_begin(&u, decoder, data, size, w, h, d, 1)) {
    glTexImage3D(target, level, (GLint)storage, w, h, d, border, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
    etc_put(&u, target, level, 0, 0, 0, 1);
    etc_end(&u);
    etc_set(bound_texture(target), internal);
    copy_track_image(target, level, internal, storage, w, h, d);
    if (start) tex_note(internal | 0x50000u, (unsigned long long)size, start);
    return;
  }
  if (!storage && g_etc_live) etc_set(bound_texture(target), 0);
  copy_track_image(target, level, internal, 0, w, h, d);
  real(target, level, internal, w, h, d, border, size, data);
  if (start) tex_note(internal | 0x20000u, (unsigned long long)size, start);
}

void gles_compressed_tex_sub_image_3d(void (BRIDGE_MS* real)(GLenum, GLint, GLint, GLint, GLint, GLsizei, GLsizei, GLsizei,
                                                              GLenum, GLsizei, const void*),
                                      GLenum target, GLint level, GLint x, GLint y, GLint z, GLsizei w, GLsizei h,
                                      GLsizei d, GLenum format, GLsizei size, const void* data) {
  const unsigned long long start = tex_stats_enabled() ? tex_now_ns() : 0;
  int decoder;
  int use_driver = 1;
  if (gles_etc_storage_format(format, &decoder) && d > 0 &&
      !etc_sub_valid(target, format, w, h, d, size, data, &use_driver) && !use_driver)
    return;
  struct etc_upload u;
  if (!use_driver && etc_begin(&u, decoder, data, size, w, h, d, 0)) {
    etc_put(&u, target, level, x, y, z, 1);
    etc_end(&u);
    if (start) tex_note(format | 0x50000u, (unsigned long long)size, start);
    return;
  }
  real(target, level, x, y, z, w, h, d, format, size, data);
  if (start) tex_note(format | 0x20000u, (unsigned long long)size, start);
}

void gles_tex_storage_2d(void (BRIDGE_MS* real)(GLenum, GLsizei, GLenum, GLsizei, GLsizei), GLenum target, GLsizei levels,
                         GLenum internal, GLsizei w, GLsizei h) {
  int decoder;
  const GLenum storage = gles_etc_storage_format(internal, &decoder);
  real(target, levels, storage ? storage : internal, w, h);
  if (storage || g_etc_live) etc_set(bound_texture(target), storage ? internal : 0);
  copy_track_storage(target, levels, internal, storage, w, h, 1);
}

enum { kProgShader = 1, kProgProgram, kProgStages = 6 };
enum { kProgSource = 1, kProgCompiled = 2, kProgDeleted = 4, kProgSkip = 8, kProgHint = 16 };
enum { kProgMagic = 0x31504737, kProgBlobMax = 16 << 20, kProgFolderMax = 64 << 20 };

static const char kProgVersion[] = "blox7 gl programs 2";

struct prog_object {
  GLuint name;
  int kind, flags, count;
  GLenum type;
  unsigned refs;
  GLuint shaders[kProgStages];
  unsigned char source[16], compiled[16], bindings[16];
};

struct prog_hash {
  uint64_t h1, h2;
  size_t length, used;
  unsigned char tail[16];
};

struct prog_file {
  uint32_t magic, format;
  uint64_t size;
  unsigned char key[16], check[16];
};

struct prog_job {
  struct prog_job* next;
  unsigned char key[16];
  GLenum format;
  int touch;
  size_t size;
  void* blob;
  char path[];
};

struct prog_aged {
  time_t when;
  long long size;
  char name[33];
};

static unsigned char g_prog_device[16];
static GLint g_prog_formats[64];
static int g_prog_format_count;
static char g_prog_dir[768];
static struct prog_object* g_prog;
static size_t g_prog_cap, g_prog_used;
static struct prog_job *g_prog_jobs, **g_prog_last = &g_prog_jobs;
static int g_prog_writer;
static pthread_mutex_t g_prog_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_prog_wake = PTHREAD_COND_INITIALIZER;
static void (BRIDGE_MS* g_real_program_binary)(GLuint, GLenum, const void*, GLsizei);
static void (BRIDGE_MS* g_real_get_program_binary)(GLuint, GLsizei, GLsizei*, GLenum*, void*);
static void (BRIDGE_MS* g_real_program_parameteri)(GLuint, GLenum, GLint);
static void (BRIDGE_MS* g_real_get_programiv)(GLuint, GLenum, GLint*);

static uint64_t prog_rotl(uint64_t x, int r) { return (x << r) | (x >> (64 - r)); }

static uint64_t prog_mix(uint64_t k) {
  k = (k ^ (k >> 33)) * 0xff51afd7ed558ccdull;
  k = (k ^ (k >> 33)) * 0xc4ceb9fe1a85ec53ull;
  return k ^ (k >> 33);
}

static void prog_block(struct prog_hash* h, const unsigned char* p) {
  uint64_t k1, k2;
  memcpy(&k1, p, 8);
  memcpy(&k2, p + 8, 8);
  h->h1 ^= prog_rotl(k1 * 0x87c37b91114253d5ull, 31) * 0x4cf5ad432745937full;
  h->h1 = (prog_rotl(h->h1, 27) + h->h2) * 5 + 0x52dce729;
  h->h2 ^= prog_rotl(k2 * 0x4cf5ad432745937full, 33) * 0x87c37b91114253d5ull;
  h->h2 = (prog_rotl(h->h2, 31) + h->h1) * 5 + 0x38495ab5;
}

static void prog_feed(struct prog_hash* h, const void* data, size_t n) {
  const unsigned char* p = data;
  h->length += n;
  if (h->used) {
    const size_t take = n < 16 - h->used ? n : 16 - h->used;
    memcpy(h->tail + h->used, p, take);
    h->used += take;
    p += take;
    n -= take;
    if (h->used < 16) return;
    prog_block(h, h->tail);
    h->used = 0;
  }
  for (; n >= 16; p += 16, n -= 16) prog_block(h, p);
  memcpy(h->tail, p, n);
  h->used = n;
}

static void prog_done(struct prog_hash* h, unsigned char out[16]) {
  uint64_t k1 = 0, k2 = 0;
  for (size_t i = h->used; i > 8; i--) k2 = (k2 << 8) | h->tail[i - 1];
  for (size_t i = h->used < 8 ? h->used : 8; i > 0; i--) k1 = (k1 << 8) | h->tail[i - 1];
  if (h->used > 8) h->h2 ^= prog_rotl(k2 * 0x4cf5ad432745937full, 33) * 0x87c37b91114253d5ull;
  if (h->used) h->h1 ^= prog_rotl(k1 * 0x87c37b91114253d5ull, 31) * 0x4cf5ad432745937full;
  h->h1 ^= h->length;
  h->h2 ^= h->length;
  h->h1 += h->h2;
  h->h2 += h->h1;
  h->h1 = prog_mix(h->h1);
  h->h2 = prog_mix(h->h2);
  h->h1 += h->h2;
  h->h2 += h->h1;
  memcpy(out, &h->h1, 8);
  memcpy(out + 8, &h->h2, 8);
}

static void prog_digest(GLenum format, const void* data, size_t n, unsigned char out[16]) {
  struct prog_hash h = {0};
  const uint32_t tag = format;
  prog_feed(&h, &tag, sizeof tag);
  prog_feed(&h, data, n);
  prog_done(&h, out);
}

static int prog_format_known(GLenum format) {
  for (int i = 0; i < g_prog_format_count; i++)
    if ((GLenum)g_prog_formats[i] == format) return 1;
  return 0;
}

static size_t prog_slot(GLuint name) {
  size_t i = ((size_t)name * 2654435761u) & (g_prog_cap - 1);
  while (g_prog[i].name && g_prog[i].name != name) i = (i + 1) & (g_prog_cap - 1);
  return i;
}

static struct prog_object* prog_find(GLuint name) {
  struct prog_object* e = name && g_prog_cap ? &g_prog[prog_slot(name)] : NULL;
  return e && e->kind ? e : NULL;
}

static struct prog_object* prog_entry(GLuint name) {
  if ((g_prog_used + 1) * 2 > g_prog_cap) {
    size_t live = 0, cap = 256;
    for (size_t i = 0; i < g_prog_cap; i++) live += g_prog[i].kind != 0;
    while (cap < (live + 1) * 4) cap *= 2;
    struct prog_object* table = calloc(cap, sizeof *table);
    if (!table) return NULL;
    struct prog_object* old = g_prog;
    const size_t old_cap = g_prog_cap;
    g_prog = table;
    g_prog_cap = cap;
    g_prog_used = live;
    for (size_t i = 0; i < old_cap; i++)
      if (old[i].kind) g_prog[prog_slot(old[i].name)] = old[i];
    free(old);
  }
  struct prog_object* e = &g_prog[prog_slot(name)];
  if (!e->name) {
    e->name = name;
    g_prog_used++;
  }
  return e;
}

static void prog_remove(struct prog_object* e) {
  const GLuint name = e->name;
  memset(e, 0, sizeof *e);
  e->name = name;
}

static void prog_release(GLuint shader) {
  struct prog_object* s = prog_find(shader);
  if (s && s->kind == kProgShader && s->refs && --s->refs == 0 && (s->flags & kProgDeleted)) prog_remove(s);
}

static void prog_drop(struct prog_object* e) {
  for (size_t i = 0; e->kind == kProgShader && e->refs && i < g_prog_cap; i++)
    for (int k = 0; g_prog[i].kind == kProgProgram && k < g_prog[i].count; k++)
      if (g_prog[i].shaders[k] == e->name) g_prog[i].flags |= kProgSkip;
  for (int k = 0; e->kind == kProgProgram && k < e->count; k++) prog_release(e->shaders[k]);
  prog_remove(e);
}

static void prog_new(GLuint name, int kind, GLenum type) {
  struct prog_object* e = prog_find(name);
  if (e) prog_drop(e);
  if ((e = prog_entry(name)) == NULL) return;
  e->kind = kind;
  e->type = type;
}

static void prog_skip(GLuint program) {
  struct prog_object* p = prog_find(program);
  if (p && p->kind == kProgProgram) p->flags |= kProgSkip;
}

static void prog_reset(void) {
  g_prog_on = 0;
  free(g_prog);
  g_prog = NULL;
  g_prog_cap = g_prog_used = 0;
}

static void prog_source(GLuint shader, GLsizei count, const GLchar* const* strings, const GLint* lengths) {
  struct prog_object* s = prog_find(shader);
  if (!s || s->kind != kProgShader) return;
  s->flags &= ~kProgSource;
  if (count < 1 || !strings || (s->flags & kProgDeleted)) return;
  struct prog_hash h = {0};
  for (GLsizei i = 0; i < count; i++) {
    if (!strings[i]) return;
    prog_feed(&h, strings[i], lengths && lengths[i] >= 0 ? (size_t)lengths[i] : strlen(strings[i]));
  }
  prog_done(&h, s->source);
  s->flags |= kProgSource;
}

static void prog_compiled(GLuint shader) {
  struct prog_object* s = prog_find(shader);
  if (!s || s->kind != kProgShader) return;
  s->flags &= ~kProgCompiled;
  if ((s->flags & (kProgSource | kProgDeleted)) != kProgSource) return;
  memcpy(s->compiled, s->source, sizeof s->compiled);
  s->flags |= kProgCompiled;
}

GLuint gles_create_shader(GLuint (BRIDGE_MS* real)(GLenum), GLenum type) {
  const GLuint shader = real(type);
  if (g_prog_on && shader) prog_new(shader, kProgShader, type);
  return shader;
}

void gles_delete_shader(void (BRIDGE_MS* real)(GLuint), GLuint shader) {
  struct prog_object* s = g_prog_on ? prog_find(shader) : NULL;
  if (s && s->kind == kProgShader && s->refs) s->flags |= kProgDeleted;
  else if (s && s->kind == kProgShader) prog_remove(s);
  real(shader);
}

void gles_shader_binary(void (BRIDGE_MS* real)(GLsizei, const GLuint*, GLenum, const void*, GLsizei), GLsizei count,
                        const GLuint* shaders, GLenum format, const void* binary, GLsizei length) {
  for (GLsizei i = 0; g_prog_on && shaders && i < count; i++) {
    struct prog_object* s = prog_find(shaders[i]);
    if (s && s->kind == kProgShader) s->flags &= ~(kProgSource | kProgCompiled);
  }
  real(count, shaders, format, binary, length);
}

GLuint gles_create_program(GLuint (BRIDGE_MS* real)(void)) {
  const GLuint program = real();
  if (g_prog_on && program) prog_new(program, kProgProgram, 0);
  return program;
}

void gles_delete_program(void (BRIDGE_MS* real)(GLuint), GLuint program) {
  struct prog_object* p = g_prog_on ? prog_find(program) : NULL;
  if (p && p->kind == kProgProgram) prog_drop(p);
  real(program);
}

static void prog_attach(GLuint program, GLuint shader) {
  struct prog_object* p = prog_find(program);
  struct prog_object* s = prog_find(shader);
  if (!p || p->kind != kProgProgram || (s && s->kind != kProgShader)) return;
  int known = s && !(s->flags & kProgDeleted) && p->count < kProgStages;
  for (int i = 0; i < p->count; i++) {
    const struct prog_object* o = prog_find(p->shaders[i]);
    if (p->shaders[i] == shader || (s && o && o->type == s->type)) return;
    if (!o) known = 0;
  }
  if (!known) {
    p->flags |= kProgSkip;
    return;
  }
  p->shaders[p->count++] = shader;
  s->refs++;
}

static void prog_detach(GLuint program, GLuint shader) {
  struct prog_object* p = prog_find(program);
  for (int i = 0; p && p->kind == kProgProgram && i < p->count; i++) {
    if (p->shaders[i] != shader) continue;
    memmove(&p->shaders[i], &p->shaders[i + 1], (size_t)(p->count - i - 1) * sizeof *p->shaders);
    p->count--;
    prog_release(shader);
    return;
  }
}

static void prog_bind(GLuint program, GLuint index, const GLchar* name) {
  struct prog_object* p = prog_find(program);
  if (!p || p->kind != kProgProgram) return;
  if (!name) {
    p->flags |= kProgSkip;
    return;
  }
  const size_t n = strlen(name);
  struct prog_hash h = {0};
  prog_feed(&h, p->bindings, sizeof p->bindings);
  prog_feed(&h, &index, sizeof index);
  prog_feed(&h, &n, sizeof n);
  prog_feed(&h, name, n);
  prog_done(&h, p->bindings);
}

void gles_attach_shader(void (BRIDGE_MS* real)(GLuint, GLuint), GLuint program, GLuint shader) {
  if (g_prog_on) prog_attach(program, shader);
  real(program, shader);
}

void gles_detach_shader(void (BRIDGE_MS* real)(GLuint, GLuint), GLuint program, GLuint shader) {
  if (g_prog_on) prog_detach(program, shader);
  real(program, shader);
}

void gles_bind_attrib_location(void (BRIDGE_MS* real)(GLuint, GLuint, const GLchar*), GLuint program, GLuint index,
                               const GLchar* name) {
  if (g_prog_on) prog_bind(program, index, name);
  real(program, index, name);
}

void gles_transform_feedback_varyings(void (BRIDGE_MS* real)(GLuint, GLsizei, const GLchar* const*, GLenum),
                                      GLuint program, GLsizei count, const GLchar* const* varyings, GLenum mode) {
  if (g_prog_on) prog_skip(program);
  real(program, count, varyings, mode);
}

void gles_bind_frag_data_location(void (BRIDGE_MS* real)(GLuint, GLuint, const GLchar*), GLuint program, GLuint color,
                                  const GLchar* name) {
  if (g_prog_on) prog_skip(program);
  real(program, color, name);
}

void gles_bind_frag_data_location_indexed(void (BRIDGE_MS* real)(GLuint, GLuint, GLuint, const GLchar*), GLuint program,
                                          GLuint color, GLuint index, const GLchar* name) {
  if (g_prog_on) prog_skip(program);
  real(program, color, index, name);
}

void gles_program_parameteri(void (BRIDGE_MS* real)(GLuint, GLenum, GLint), GLuint program, GLenum pname, GLint value) {
  struct prog_object* p = g_prog_on ? prog_find(program) : NULL;
  if (p && p->kind == kProgProgram && (value == GL_FALSE || value == GL_TRUE)) {
    if (pname == GL_PROGRAM_SEPARABLE && value == GL_TRUE) p->flags |= kProgSkip;
    if (pname == GL_PROGRAM_BINARY_RETRIEVABLE_HINT) p->flags = value ? p->flags | kProgHint : p->flags & ~kProgHint;
  }
  real(program, pname, value);
}

void gles_program_binary(void (BRIDGE_MS* real)(GLuint, GLenum, const void*, GLsizei), GLuint program, GLenum format,
                         const void* binary, GLsizei length) {
  if (g_prog_on) prog_skip(program);
  real(program, format, binary, length);
}

static void prog_path(const unsigned char key[16], char* out, size_t capacity) {
  size_t used = (size_t)snprintf(out, capacity, "%s/", g_prog_dir);
  for (int i = 0; i < 16 && used + 3 <= capacity; i++)
    used += (size_t)snprintf(out + used, capacity - used, "%02x", key[i]);
}

static int prog_named(const char* name) {
  for (int i = 0; i < 32; i++)
    if (!((name[i] >= '0' && name[i] <= '9') || (name[i] >= 'a' && name[i] <= 'f'))) return 0;
  return name[32] == '\0';
}

static int prog_older(const void* a, const void* b) {
  const time_t x = ((const struct prog_aged*)a)->when, y = ((const struct prog_aged*)b)->when;
  return (x > y) - (x < y);
}

static long long prog_trim(const char* dir) {
  DIR* d = opendir(dir);
  if (!d) return 0;
  struct prog_aged* files = NULL;
  size_t count = 0, capacity = 0;
  long long total = 0;
  char path[1100];
  struct dirent* e;
  while ((e = readdir(d))) {
    const size_t n = strlen(e->d_name);
    struct stat st;
    snprintf(path, sizeof path, "%s/%s", dir, e->d_name);
    if (n > 4 && strcmp(e->d_name + n - 4, ".tmp") == 0) remove(path);
    if (!prog_named(e->d_name) || stat(path, &st) != 0 || !S_ISREG(st.st_mode)) continue;
    total += st.st_size;
    if (count == capacity) {
      const size_t more = capacity ? capacity * 2 : 256;
      struct prog_aged* grown = realloc(files, more * sizeof *files);
      if (!grown) continue;
      files = grown;
      capacity = more;
    }
    files[count].when = st.st_mtime;
    files[count].size = st.st_size;
    memcpy(files[count++].name, e->d_name, sizeof files->name);
  }
  closedir(d);
  if (total > kProgFolderMax && count) {
    qsort(files, count, sizeof *files, prog_older);
    for (size_t i = 0; i < count && total > kProgFolderMax / 4 * 3; i++) {
      snprintf(path, sizeof path, "%s/%s", dir, files[i].name);
      if (remove(path) == 0) total -= files[i].size;
    }
  }
  free(files);
  return total;
}

static long long prog_store(const struct prog_job* job) {
  static int serial;
  if (job->touch) {
    utimensat(AT_FDCWD, job->path, NULL, 0);
    return 0;
  }
  if (!job->blob) {
    remove(job->path);
    return 0;
  }
  struct prog_file header = {kProgMagic, job->format, job->size, {0}, {0}};
  memcpy(header.key, job->key, sizeof header.key);
  prog_digest(job->format, job->blob, job->size, header.check);
  char temp[1100];
  snprintf(temp, sizeof temp, "%s.%d.%d.tmp", job->path, (int)getpid(), serial++);
  FILE* f = fopen(temp, "wb");
  if (!f) return 0;
  const int ok = fwrite(&header, sizeof header, 1, f) == 1 && fwrite(job->blob, 1, job->size, f) == job->size;
  if (fclose(f) != 0 || !ok || rename(temp, job->path) != 0) {
    remove(temp);
    return 0;
  }
  return (long long)(sizeof header + job->size);
}

static void* prog_writer(void* unused) {
  (void)unused;
  long long total = -1;
  for (;;) {
    pthread_mutex_lock(&g_prog_lock);
    while (!g_prog_jobs) pthread_cond_wait(&g_prog_wake, &g_prog_lock);
    struct prog_job* job = g_prog_jobs;
    if ((g_prog_jobs = job->next) == NULL) g_prog_last = &g_prog_jobs;
    pthread_mutex_unlock(&g_prog_lock);
    char dir[1024];
    snprintf(dir, sizeof dir, "%.*s", (int)(strlen(job->path) - 33), job->path);
    if (total < 0) total = prog_trim(dir);
    total += prog_store(job);
    if (total > kProgFolderMax) total = prog_trim(dir);
    free(job->blob);
    free(job);
  }
}

static void prog_queue(const unsigned char key[16], GLenum format, int touch, void* blob, size_t size) {
  char path[1024];
  prog_path(key, path, sizeof path);
  const size_t length = strlen(path) + 1;
  struct prog_job* job = malloc(sizeof *job + length);
  if (!job) {
    free(blob);
    return;
  }
  job->next = NULL;
  memcpy(job->key, key, sizeof job->key);
  job->format = format;
  job->touch = touch;
  job->size = size;
  job->blob = blob;
  memcpy(job->path, path, length);
  pthread_mutex_lock(&g_prog_lock);
  if (!g_prog_writer) {
    pthread_t thread;
    g_prog_writer = pthread_create(&thread, NULL, prog_writer, NULL) == 0 ? 1 : -1;
    if (g_prog_writer > 0) pthread_detach(thread);
  }
  if (g_prog_writer > 0) {
    *g_prog_last = job;
    g_prog_last = &job->next;
    pthread_cond_signal(&g_prog_wake);
    job = NULL;
  }
  pthread_mutex_unlock(&g_prog_lock);
  if (job) {
    free(job->blob);
    free(job);
  }
}

static int prog_key(const struct prog_object* p, unsigned char key[16]) {
  struct prog_hash h = {0};
  prog_feed(&h, g_prog_device, sizeof g_prog_device);
  prog_feed(&h, p->bindings, sizeof p->bindings);
  prog_feed(&h, &p->count, sizeof p->count);
  for (int i = 0; i < p->count; i++) {
    const struct prog_object* s = prog_find(p->shaders[i]);
    if (!s || s->kind != kProgShader || !(s->flags & kProgCompiled)) return 0;
    prog_feed(&h, &s->type, sizeof s->type);
    prog_feed(&h, s->compiled, sizeof s->compiled);
  }
  prog_done(&h, key);
  return 1;
}

static int prog_load(GLuint program, const unsigned char key[16], size_t* bytes) {
  char path[1024];
  prog_path(key, path, sizeof path);
  FILE* f = fopen(path, "rb");
  *bytes = 0;
  if (!f) return 0;
  struct prog_file header;
  unsigned char check[16];
  void* blob = NULL;
  int ok = fread(&header, sizeof header, 1, f) == 1 && header.magic == kProgMagic &&
           memcmp(header.key, key, sizeof header.key) == 0 && header.size && header.size <= kProgBlobMax &&
           (blob = malloc((size_t)header.size)) != NULL && fread(blob, 1, (size_t)header.size, f) == header.size;
  fclose(f);
  if (ok) {
    prog_digest(header.format, blob, (size_t)header.size, check);
    ok = memcmp(check, header.check, sizeof check) == 0 && prog_format_known(header.format);
  }
  if (ok) {
    GLint status = GL_FALSE;
    g_real_program_binary(program, header.format, blob, (GLsizei)header.size);
    g_real_get_programiv(program, GL_LINK_STATUS, &status);
    ok = status == GL_TRUE;
  }
  if (blob) *bytes = (size_t)header.size;
  free(blob);
  prog_queue(key, 0, ok, NULL, 0);
  return ok ? 1 : -1;
}

static void prog_link(void (BRIDGE_MS* real)(GLuint), GLuint program, unsigned long long start) {
  const struct prog_object* p = prog_find(program);
  unsigned char key[16];
  if (!p || p->kind != kProgProgram || (p->flags & kProgSkip) || !p->count || !prog_key(p, key)) {
    real(program);
    return;
  }
  const int hinted = (p->flags & kProgHint) != 0;
  size_t loaded = 0;
  const int found = prog_load(program, key, &loaded);
  if (found > 0) {
    if (start) tex_note(kCallProgramHit, loaded, start);
    return;
  }
  if (found < 0 && start) {
    tex_note(kCallProgramRefused, loaded, start);
    start = tex_now_ns();
  }
  GLint status = GL_FALSE, length = 0;
  GLsizei size = 0;
  GLenum format = 0;
  if (!hinted) g_real_program_parameteri(program, GL_PROGRAM_BINARY_RETRIEVABLE_HINT, GL_TRUE);
  real(program);
  g_real_get_programiv(program, GL_LINK_STATUS, &status);
  if (status == GL_TRUE) g_real_get_programiv(program, GL_PROGRAM_BINARY_LENGTH, &length);
  void* blob = length > 0 && length <= kProgBlobMax ? malloc((size_t)length) : NULL;
  if (blob) g_real_get_program_binary(program, length, &size, &format, blob);
  if (!hinted) g_real_program_parameteri(program, GL_PROGRAM_BINARY_RETRIEVABLE_HINT, GL_FALSE);
  if (size > 0 && size <= length) prog_queue(key, format, 0, blob, (size_t)size);
  else free(blob);
  if (start) tex_note(kCallProgramMiss, (unsigned long long)(size > 0 ? size : 0), start);
}

void gles_link_program(void (BRIDGE_MS* real)(GLuint), GLuint program) {
  const unsigned long long start = tex_stats_enabled() ? tex_now_ns() : 0;
  if (g_prog_on) prog_link(real, program, start);
  else real(program);
  if (start) tex_note(kCallLinkProgram, 0, start);
}

void gles_buffer_data(void (BRIDGE_MS* real)(GLenum, GLsizeiptr, const void*, GLenum), GLenum target, GLsizeiptr size,
                      const void* data, GLenum usage) {
  const unsigned long long start = tex_stats_enabled() ? tex_now_ns() : 0;
  real(target, size, data, usage);
  if (start) tex_note(kCallBufferData, (unsigned long long)size, start);
}

void gles_buffer_sub_data(void (BRIDGE_MS* real)(GLenum, GLintptr, GLsizeiptr, const void*), GLenum target,
                          GLintptr offset, GLsizeiptr size, const void* data) {
  const unsigned long long start = tex_stats_enabled() ? tex_now_ns() : 0;
  real(target, offset, size, data);
  if (start) tex_note(kCallBufferSubData, (unsigned long long)size, start);
}

static GLenum (BRIDGE_MS* g_reset_status)(void);
static void* (BRIDGE_MS* g_current_display)(void);
static unsigned (BRIDGE_MS* g_display_attrib)(void*, int, intptr_t*);
static unsigned (BRIDGE_MS* g_device_attrib)(void*, int, intptr_t*);

void gles_reset_status_source(void* status) { g_reset_status = (GLenum (BRIDGE_MS*)(void))status; }

void gles_device_source(void* current_display, void* display_attrib, void* device_attrib) {
  g_current_display = (void* (BRIDGE_MS*)(void))current_display;
  g_display_attrib = (unsigned (BRIDGE_MS*)(void*, int, intptr_t*))display_attrib;
  g_device_attrib = (unsigned (BRIDGE_MS*)(void*, int, intptr_t*))device_attrib;
}

static int device_removed_reason(long* reason) {
  enum { kEglDevice = 0x322C, kEglD3D11Device = 0x33A1, kGetDeviceRemovedReason = 39 };
  void* display = g_current_display && g_display_attrib && g_device_attrib ? g_current_display() : NULL;
  intptr_t device = 0, d3d11 = 0;
  if (!display || !g_display_attrib(display, kEglDevice, &device) || !device ||
      !g_device_attrib((void*)device, kEglD3D11Device, &d3d11) || !d3d11)
    return 0;
  long (BRIDGE_MS* removed_reason)(void*) = (*(long (BRIDGE_MS***)(void*))d3d11)[kGetDeviceRemovedReason];
  *reason = removed_reason((void*)d3d11);
  return 1;
}

static const char* removed_reason_name(long reason) {
  switch ((unsigned long)reason) {
    case 0x887A0005ul: return "the gpu was removed";
    case 0x887A0006ul: return "the gpu hung";
    case 0x887A0007ul: return "the gpu was reset";
    case 0x887A0020ul: return "the driver failed";
    default: return "unknown reason";
  }
}

void gles_end_if_context_lost(const char* failed) {
  const GLenum status = g_reset_status ? g_reset_status() : GL_NO_ERROR;
  if (status == GL_NO_ERROR) return;
  long reason = 0;
  const int known = device_removed_reason(&reason);
  if (known && reason == 0) {
    fprintf(stderr, "[gles] out of graphics memory: %s failed and the context is lost (reset status 0x%04x)\n", failed,
            status);
    __w32_fatal("Roblox ran out of memory for its graphics and can't draw anymore. Close other programs or pick Low in "
                "Settings, then start it again.");
  }
  if (known)
    fprintf(stderr,
            "[gles] the graphics driver was reset: %s failed and the context is lost "
            "(reset status 0x%04x, %s, 0x%08lx)\n",
            failed, status, removed_reason_name(reason), (unsigned long)reason);
  else
    fprintf(stderr, "[gles] the graphics driver was reset: %s failed and the context is lost (reset status 0x%04x)\n",
            failed, status);
  __w32_fatal("The graphics driver restarted, Roblox can't draw anymore. Start it again.");
}

// tried orphaning roblox's buffer maps: 5x faster in texbench, way worse in bedwars. don't
void* gles_map_buffer_range(void* (BRIDGE_MS* real)(GLenum, GLintptr, GLsizeiptr, GLbitfield), GLenum target,
                            GLintptr offset, GLsizeiptr length, GLbitfield access) {
  const unsigned long long start = tex_stats_enabled() ? tex_now_ns() : 0;
  void* mapped = real(target, offset, length, access);
  if (__builtin_expect(mapped == NULL, 0)) gles_end_if_context_lost("glMapBufferRange");
  if (start) {
    tex_note(kCallMapBufferRange, (unsigned long long)length, start);
    const unsigned long long ns = tex_now_ns() - start;
    if (ns > 4000000) {
      GLint buffer = 0, size = 0, usage = 0;
      const GLenum binding = target == GL_ARRAY_BUFFER ? GL_ARRAY_BUFFER_BINDING
                           : target == GL_ELEMENT_ARRAY_BUFFER ? GL_ELEMENT_ARRAY_BUFFER_BINDING
                           : target == GL_UNIFORM_BUFFER ? GL_UNIFORM_BUFFER_BINDING
                           : target == GL_COPY_WRITE_BUFFER ? GL_COPY_WRITE_BUFFER_BINDING
                           : target == GL_PIXEL_UNPACK_BUFFER ? GL_PIXEL_UNPACK_BUFFER_BINDING : 0;
      if (binding) glGetIntegerv(binding, &buffer);
      glGetBufferParameteriv(target, GL_BUFFER_SIZE, &size);
      glGetBufferParameteriv(target, GL_BUFFER_USAGE, &usage);
      fprintf(stderr, "[gl-map] %.1f ms: target 0x%x buffer %d (%d bytes, usage 0x%x) offset %lld length %lld access 0x%x\n",
              (double)ns / 1e6, target, buffer, size, usage, (long long)offset, (long long)length, access);
    }
  }
  return mapped;
}

GLboolean gles_unmap_buffer(GLboolean (BRIDGE_MS* real)(GLenum), GLenum target) {
  const unsigned long long start = tex_stats_enabled() ? tex_now_ns() : 0;
  const GLboolean ok = real(target);
  if (start) tex_note(kCallUnmapBuffer, 0, start);
  return ok;
}

GLenum gles_client_wait_sync(GLenum (BRIDGE_MS* real)(GLsync, GLbitfield, GLuint64), GLsync sync, GLbitfield flags,
                             GLuint64 timeout) {
  const unsigned long long start = tex_stats_enabled() ? tex_now_ns() : 0;
  const GLenum result = real(sync, flags, timeout);
  if (start) tex_note(kCallClientWaitSync, 0, start);
  return result;
}

void gles_finish(void (BRIDGE_MS* real)(void)) {
  const unsigned long long start = tex_stats_enabled() ? tex_now_ns() : 0;
  real();
  if (start) tex_note(kCallFinish, 0, start);
}

void gles_flush(void (BRIDGE_MS* real)(void)) {
  const unsigned long long start = tex_stats_enabled() ? tex_now_ns() : 0;
  real();
  if (start) tex_note(kCallFlush, 0, start);
}

void gles_read_pixels(void (BRIDGE_MS* real)(GLint, GLint, GLsizei, GLsizei, GLenum, GLenum, void*), GLint x, GLint y,
                      GLsizei w, GLsizei h, GLenum format, GLenum type, void* pixels) {
  const unsigned long long start = tex_stats_enabled() ? tex_now_ns() : 0;
  real(x, y, w, h, format, type, pixels);
  if (start) tex_note(kCallReadPixels, (unsigned long long)w * (unsigned long long)h * 4, start);
}

void gles_tex_storage_3d(void (BRIDGE_MS* real)(GLenum, GLsizei, GLenum, GLsizei, GLsizei, GLsizei), GLenum target,
                         GLsizei levels, GLenum internal, GLsizei w, GLsizei h, GLsizei d) {
  int decoder;
  const GLenum storage = gles_etc_storage_format(internal, &decoder);
  real(target, levels, storage ? storage : internal, w, h, d);
  if (storage || g_etc_live) etc_set(bound_texture(target), storage ? internal : 0);
  copy_track_storage(target, levels, internal, storage, w, h, d);
}

static void copy_track_upload(GLenum target, GLint level, GLint x, GLint y, GLint z, GLsizei w, GLsizei h, GLsizei d,
                              GLenum format, GLenum type, const void* pixels);

void gles_tex_sub_image_3d(void (BRIDGE_MS* real)(GLenum, GLint, GLint, GLint, GLint, GLsizei, GLsizei, GLsizei, GLenum, GLenum,
                                                   const void*),
                           GLenum target, GLint level, GLint x, GLint y, GLint z, GLsizei w, GLsizei h, GLsizei d,
                           GLenum format, GLenum type, const void* pixels) {
  copy_track_upload(target, level, x, y, z, w, h, d, format, type, pixels);
  if (!tex_stats_enabled() || g_tex_nested) {
    real(target, level, x, y, z, w, h, d, format, type, pixels);
    return;
  }
  const unsigned long long start = tex_now_ns();
  real(target, level, x, y, z, w, h, d, format, type, pixels);
  tex_note(format | 0x30000u, (unsigned long long)w * (unsigned long long)h * (unsigned long long)d * tex_pixel_bytes(format, type),
           start);
}

#define GL_BACK_LEFT 0x0402

static int g_window_srgb, g_window_checked;
static int g_window_format[5];
static int g_copy_state, g_copy_srgb_control;
static int g_marker_state;
static void copy_reset(void);

void gles_window_reset(void) {
  g_window_checked = 0;
  g_window_srgb = 0;
  memset(g_window_format, 0, sizeof g_window_format);
  g_copy_state = 0;
  g_marker_state = 0;
  copy_reset();
  prog_reset();
}

static int has_extension(const char* list, const char* name) {
  const size_t n = strlen(name);
  for (const char* p = list; (p = strstr(p, name)) != NULL; p += n)
    if ((p == list || p[-1] == ' ') && (p[n] == ' ' || p[n] == '\0')) return 1;
  return 0;
}

static const char kMarkerExtension[] = "GL_EXT_debug_marker";
enum { kMarkerNative = 1, kMarkerAdded = 2 };

static const GLubyte* (BRIDGE_MS* g_real_get_string)(GLenum);
static void (BRIDGE_MS* g_real_clip_control)(GLenum, GLenum);
static void (BRIDGE_MS* g_real_insert_marker)(GLsizei, const GLchar*);
static void (BRIDGE_MS* g_real_push_marker)(GLsizei, const GLchar*);
static void (BRIDGE_MS* g_real_pop_marker)(void);

static int marker_state(void) {
  if (!g_marker_state && g_real_get_string) {
    const char* list = (const char*)g_real_get_string(GL_EXTENSIONS);
    if (list) g_marker_state = has_extension(list, kMarkerExtension) ? kMarkerNative : kMarkerAdded;
  }
  return g_marker_state;
}

static int marker_added(void) { return marker_state() == kMarkerAdded; }

static const char kCopyExtension[] = "GL_EXT_copy_image";
enum { kCopyCore = 1, kCopyExt, kCopyOes, kCopyEmulated, kCopyNone };

static int copy_state(void) {
  if (g_copy_state || !g_real_get_string) return g_copy_state;
  const char* version = (const char*)g_real_get_string(GL_VERSION);
  const char* list = (const char*)g_real_get_string(GL_EXTENSIONS);
  int major = 0, minor = 0;
  if (!version || !list) return 0;
  if (sscanf(version, "OpenGL ES %d.%d", &major, &minor) != 2) major = 0;
  if (major > 3 || (major == 3 && minor >= 2)) g_copy_state = kCopyCore;
  else if (has_extension(list, kCopyExtension)) g_copy_state = kCopyExt;
  else if (has_extension(list, "GL_OES_copy_image")) g_copy_state = kCopyOes;
  else g_copy_state = major == 3 && !has_extension(list, "GL_KHR_texture_compression_astc_ldr") ? kCopyEmulated : kCopyNone;
  g_copy_srgb_control = has_extension(list, "GL_EXT_sRGB_write_control");
  if (g_copy_state == kCopyEmulated) fprintf(stderr, "[gles] the driver can't copy images, the bridge does it\n");
  return g_copy_state;
}

static int copy_emulating(void) { return copy_state() == kCopyEmulated; }

static int added_count(void) { return marker_added() + copy_emulating(); }

static const char* added_name(int index) {
  if (marker_added() && index-- == 0) return kMarkerExtension;
  return index == 0 && copy_emulating() ? kCopyExtension : NULL;
}

const GLubyte* gles_get_string(const GLubyte* (BRIDGE_MS* real)(GLenum), GLenum name) {
  const GLubyte* value = real(name);
  const int added = name == GL_EXTENSIONS && value ? added_count() : 0;
  if (!added) return value;
  char prefix[sizeof kMarkerExtension + sizeof kCopyExtension + 1] = "";
  for (int i = 0; i < added; i++) strcat(strcat(prefix, added_name(i)), " ");
  static char* listed[4];
  static volatile int lock;
  const size_t length = strlen(prefix), n = strlen((const char*)value);
  char* found = NULL;
  while (__atomic_exchange_n(&lock, 1, __ATOMIC_ACQUIRE)) {
  }
  for (int i = 0; i < 4 && !found; i++) {
    if (listed[i] && strncmp(listed[i], prefix, length) == 0 && strcmp(listed[i] + length, (const char*)value) == 0)
      found = listed[i];
    else if (!listed[i] && (listed[i] = malloc(length + n + 1)) != NULL) {
      found = listed[i];
      memcpy(found, prefix, length);
      memcpy(found + length, value, n + 1);
    }
  }
  __atomic_store_n(&lock, 0, __ATOMIC_RELEASE);
  return found ? (const GLubyte*)found : value;
}

const GLubyte* gles_get_stringi(const GLubyte* (BRIDGE_MS* real)(GLenum, GLuint), GLenum name, GLuint index) {
  const GLuint added = name == GL_EXTENSIONS ? (GLuint)added_count() : 0;
  return index < added ? (const GLubyte*)added_name((int)index) : real(name, index - added);
}

static int extension_count(void (BRIDGE_MS* real)(GLenum, GLint*)) {
  GLint count = -1;
  real(GL_NUM_EXTENSIONS, &count);
  return count < 0 ? -1 : count + added_count();
}

static int prog_hides(GLenum pname) {
  return (pname == GL_NUM_PROGRAM_BINARY_FORMATS || pname == GL_PROGRAM_BINARY_FORMATS) && g_prog_on;
}

void gles_get_integerv(void (BRIDGE_MS* real)(GLenum, GLint*), GLenum pname, GLint* data) {
  if (prog_hides(pname)) {
    if (data && pname == GL_NUM_PROGRAM_BINARY_FORMATS) *data = 0;
    return;
  }
  if (pname != GL_NUM_EXTENSIONS || !data || !added_count()) {
    real(pname, data);
    return;
  }
  const int count = extension_count(real);
  if (count >= 0) *data = count;
}

static void (BRIDGE_MS* g_real_get_integerv)(GLenum, GLint*);

void gles_get_integer64v(void (BRIDGE_MS* real)(GLenum, GLint64*), GLenum pname, GLint64* data) {
  if (prog_hides(pname)) {
    if (data && pname == GL_NUM_PROGRAM_BINARY_FORMATS) *data = 0;
    return;
  }
  if (pname != GL_NUM_EXTENSIONS || !data || !g_real_get_integerv || !added_count()) {
    real(pname, data);
    return;
  }
  const int count = extension_count(g_real_get_integerv);
  if (count >= 0) *data = count;
}

void gles_get_floatv(void (BRIDGE_MS* real)(GLenum, GLfloat*), GLenum pname, GLfloat* data) {
  if (prog_hides(pname)) {
    if (data && pname == GL_NUM_PROGRAM_BINARY_FORMATS) *data = 0.0f;
    return;
  }
  if (pname != GL_NUM_EXTENSIONS || !data || !g_real_get_integerv || !added_count()) {
    real(pname, data);
    return;
  }
  const int count = extension_count(g_real_get_integerv);
  if (count >= 0) *data = (GLfloat)count;
}

void gles_get_booleanv(void (BRIDGE_MS* real)(GLenum, GLboolean*), GLenum pname, GLboolean* data) {
  if (prog_hides(pname)) {
    if (data && pname == GL_NUM_PROGRAM_BINARY_FORMATS) *data = GL_FALSE;
    return;
  }
  if (pname != GL_NUM_EXTENSIONS || !data || !g_real_get_integerv || !added_count()) {
    real(pname, data);
    return;
  }
  if (extension_count(g_real_get_integerv) >= 0) *data = GL_TRUE;
}

BRIDGE_EXPORT void GL_APIENTRY glInsertEventMarkerEXT(GLsizei length, const GLchar* marker) {
  if (g_real_insert_marker && marker_state() == kMarkerNative) g_real_insert_marker(length, marker);
}

BRIDGE_EXPORT void GL_APIENTRY glPushGroupMarkerEXT(GLsizei length, const GLchar* marker) {
  if (g_real_push_marker && marker_state() == kMarkerNative) g_real_push_marker(length, marker);
}

BRIDGE_EXPORT void GL_APIENTRY glPopGroupMarkerEXT(void) {
  if (g_real_pop_marker && marker_state() == kMarkerNative) g_real_pop_marker();
}

static int g_anisotropy_most = -1;

static int anisotropy_most(void) {
  if (!g_real_get_string || !g_real_get_integerv) return 0;
  const char* list = (const char*)g_real_get_string(GL_EXTENSIONS);
  const char* renderer = (const char*)g_real_get_string(GL_RENDERER);
  const char* choice = getenv("BLOX7_GL_ANISOTROPY");
  const char* off = NULL;
  GLint most = 0;
  if (choice && strcmp(choice, "0") == 0) off = "BLOX7_GL_ANISOTROPY is 0";
  else if (!list || !renderer || !has_extension(list, "GL_EXT_texture_filter_anisotropic")) off = "the driver doesn't have it";
  else if (strstr(renderer, "Basic Render Driver")) off = "the processor draws everything";
  else if (strstr(renderer, "Intel") && strstr(renderer, " vs_4_")) off = "this card has no Direct3D 11";
  else g_real_get_integerv(GL_MAX_TEXTURE_MAX_ANISOTROPY_EXT, &most);
  if (off) fprintf(stderr, "  [graphics] anisotropic filtering is off, %s\n", off);
  else fprintf(stderr, "  [graphics] anisotropic filtering up to %dx, Roblox picks it by graphics quality\n", most);
  return off ? 0 : most;
}

void gles_tex_parameterf(void (BRIDGE_MS* real)(GLenum, GLenum, GLfloat), GLenum target, GLenum pname, GLfloat param) {
  if (pname == GL_TEXTURE_MAX_ANISOTROPY_EXT) {
    if (g_anisotropy_most < 0) g_anisotropy_most = anisotropy_most();
    if (g_anisotropy_most < 2) return;
    if (!(param >= 1.0f)) param = 1.0f;
    if (param > (GLfloat)g_anisotropy_most) param = (GLfloat)g_anisotropy_most;
  }
  real(target, pname, param);
}

int gles_bridge_always_has(const char* name) {
  if (strncmp(name, "glCopyImageSubData", 18) == 0)
    return (!name[18] || strcmp(name + 18, "EXT") == 0 || strcmp(name + 18, "OES") == 0) && copy_emulating();
  return strcmp(name, "glInsertEventMarkerEXT") == 0 || strcmp(name, "glPushGroupMarkerEXT") == 0 ||
         strcmp(name, "glPopGroupMarkerEXT") == 0;
}

static void cube_face_target(GLenum* target, GLint* z) {
  if (*target < GL_TEXTURE_CUBE_MAP_POSITIVE_X || *target > GL_TEXTURE_CUBE_MAP_NEGATIVE_Z) return;
  *z += (GLint)(*target - GL_TEXTURE_CUBE_MAP_POSITIVE_X);
  *target = GL_TEXTURE_CUBE_MAP;
}

enum { kCopyLevels = 16, kCopyFaces = 6 };

struct copy_image {
  GLsizei w, h, d;
  GLenum format, storage;
};

struct copy_tex {
  GLuint name;
  GLenum target;
  GLsizei levels;
  struct copy_image base, *images;
  int attached;
};

struct copy_shadow {
  GLuint name;
  GLenum format, type;
  GLsizei w, h, d;
  size_t size, capacity;
  unsigned char* data;
};

static struct copy_shadow g_copy_shadows[8];
static int g_copy_shadow_count, g_copy_shadow_next, g_copy_internal;

struct copy_side {
  GLuint name;
  GLenum target;
  GLint level, x, y, z;
  struct copy_image image;
  GLint samples;
};

static struct copy_tex* g_copy_tex;
static size_t g_copy_cap, g_copy_used;

static size_t copy_slot(GLuint name) {
  size_t i = ((size_t)name * 2654435761u) & (g_copy_cap - 1);
  while (g_copy_tex[i].name && g_copy_tex[i].name != name) i = (i + 1) & (g_copy_cap - 1);
  return i;
}

static struct copy_tex* copy_find(GLuint name) {
  struct copy_tex* e = name && g_copy_cap ? &g_copy_tex[copy_slot(name)] : NULL;
  return e && e->target ? e : NULL;
}

static struct copy_tex* copy_entry(GLuint name) {
  if (!name) return NULL;
  if ((g_copy_used + 1) * 2 > g_copy_cap) {
    size_t live = 0, cap = 256;
    for (size_t i = 0; i < g_copy_cap; i++) live += g_copy_tex[i].target || g_copy_tex[i].attached;
    while (cap < (live + 1) * 4) cap *= 2;
    struct copy_tex* table = calloc(cap, sizeof *table);
    if (!table) return NULL;
    struct copy_tex* old = g_copy_tex;
    const size_t old_cap = g_copy_cap;
    g_copy_tex = table;
    g_copy_cap = cap;
    g_copy_used = live;
    for (size_t i = 0; i < old_cap; i++)
      if (old[i].target || old[i].attached) g_copy_tex[copy_slot(old[i].name)] = old[i];
    free(old);
  }
  struct copy_tex* e = &g_copy_tex[copy_slot(name)];
  if (!e->name) {
    e->name = name;
    g_copy_used++;
  }
  return e;
}

static void copy_drop(struct copy_tex* e) {
  free(e->images);
  e->images = NULL;
  e->target = 0;
  e->levels = 0;
}

static struct copy_shadow* copy_shadow_of(GLuint name) {
  for (int i = 0; name && g_copy_shadow_count && i < 8; i++)
    if (g_copy_shadows[i].name == name) return &g_copy_shadows[i];
  return NULL;
}

static void copy_shadow_drop(GLuint name) {
  struct copy_shadow* shadow = copy_shadow_of(name);
  if (!shadow) return;
  shadow->name = 0;
  g_copy_shadow_count--;
}

static void copy_reset(void) {
  for (size_t i = 0; i < g_copy_cap; i++) free(g_copy_tex[i].images);
  free(g_copy_tex);
  g_copy_tex = NULL;
  g_copy_cap = g_copy_used = 0;
  for (int i = 0; i < 8; i++) {
    free(g_copy_shadows[i].data);
    g_copy_shadows[i] = (struct copy_shadow){0, 0, 0, 0, 0, 0, 0, 0, NULL};
  }
  g_copy_shadow_count = g_copy_shadow_next = 0;
}

static GLsizei copy_half(GLsizei size, GLint shift) { return size >> shift > 1 ? size >> shift : 1; }

static void copy_track_storage(GLenum target, GLsizei levels, GLenum format, GLenum storage, GLsizei w, GLsizei h,
                               GLsizei d) {
  if (g_tex_nested || !copy_emulating()) return;
  const GLuint name = bound_texture(target);
  copy_shadow_drop(name);
  GLint immutable = GL_FALSE;
  if (name) glGetTexParameteriv(target, GL_TEXTURE_IMMUTABLE_FORMAT, &immutable);
  struct copy_tex* e = immutable == GL_TRUE ? copy_entry(name) : NULL;
  if (!e || e->levels || levels <= 0) return;
  copy_drop(e);
  e->target = target;
  e->levels = levels;
  e->base = (struct copy_image){w, h, d, format, storage ? storage : format};
}

static void copy_track_image(GLenum target, GLint level, GLenum format, GLenum storage, GLsizei w, GLsizei h, GLsizei d) {
  if (g_tex_nested || level < 0 || level >= kCopyLevels || !copy_emulating()) return;
  const int face = target >= GL_TEXTURE_CUBE_MAP_POSITIVE_X && target <= GL_TEXTURE_CUBE_MAP_NEGATIVE_Z
                       ? (int)(target - GL_TEXTURE_CUBE_MAP_POSITIVE_X)
                       : -1;
  const GLenum kind = face < 0 ? target : GL_TEXTURE_CUBE_MAP;
  const GLuint name = bound_texture(target);
  copy_shadow_drop(name);
  struct copy_tex* e = copy_entry(name);
  if (!e || e->levels || (e->target && e->target != kind)) return;
  if (!e->images && (e->images = calloc(kCopyLevels * kCopyFaces, sizeof *e->images)) == NULL) return;
  e->target = kind;
  e->images[level * kCopyFaces + (face < 0 ? 0 : face)] = (struct copy_image){w, h, d, format, storage ? storage : format};
}

static GLint copy_top(const struct copy_image* base, GLenum target, GLint level, GLint max) {
  GLsizei size = base->w > base->h ? base->w : base->h;
  if (target == GL_TEXTURE_3D && base->d > size) size = base->d;
  for (; size > 1 && level < max; size >>= 1) level++;
  return level;
}

static void copy_track_mipmap(GLenum target) {
  struct copy_tex* e = copy_emulating() ? copy_find(bound_texture(target)) : NULL;
  GLint base = 0, max = 0;
  if (!e || !e->images) return;
  glGetTexParameteriv(target, GL_TEXTURE_BASE_LEVEL, &base);
  glGetTexParameteriv(target, GL_TEXTURE_MAX_LEVEL, &max);
  if (base < 0 || base >= kCopyLevels || e->images[base * kCopyFaces].w <= 0) return;
  const struct copy_image b = e->images[base * kCopyFaces];
  const GLint top = copy_top(&b, e->target, base, max < kCopyLevels ? max : kCopyLevels - 1);
  for (GLint level = base + 1; level <= top; level++)
    for (int f = 0; f < (e->target == GL_TEXTURE_CUBE_MAP ? kCopyFaces : 1); f++)
      e->images[level * kCopyFaces + f] =
          (struct copy_image){copy_half(b.w, level - base), copy_half(b.h, level - base),
                              e->target == GL_TEXTURE_3D ? copy_half(b.d, level - base) : b.d, b.format, b.storage};
}

static void copy_track_delete(GLsizei n, const GLuint* textures) {
  if (!g_copy_cap || !textures) return;
  for (GLsizei i = 0; i < n; i++) {
    struct copy_tex* e = textures[i] ? &g_copy_tex[copy_slot(textures[i])] : NULL;
    copy_shadow_drop(textures[i]);
    if (e && e->name) {
      copy_drop(e);
      e->attached = 0;
    }
  }
}

static void copy_track_attach(GLuint texture) {
  if (g_copy_state != kCopyEmulated || g_copy_internal || !texture) return;
  copy_shadow_drop(texture);
  struct copy_tex* e = copy_entry(texture);
  if (e) e->attached = 1;
}

static GLint copy_texel_bytes(GLenum internal, GLenum format, GLenum type) {
  if (type != GL_UNSIGNED_BYTE) return 0;
  if (format == GL_RGBA) return internal == GL_RGBA8 || internal == GL_SRGB8_ALPHA8 ? 4 : 0;
  if (format == GL_RGB) return internal == GL_RGB8 || internal == GL_SRGB8 ? 3 : 0;
  if (format == GL_RG) return internal == GL_RG8 ? 2 : 0;
  return format == GL_RED && internal == GL_R8 ? 1 : 0;
}

static void copy_track_upload(GLenum target, GLint level, GLint x, GLint y, GLint z, GLsizei w, GLsizei h, GLsizei d,
                              GLenum format, GLenum type, const void* pixels) {
  if (g_tex_nested || target != GL_TEXTURE_3D || !copy_emulating()) return;
  const GLuint name = bound_texture(GL_TEXTURE_3D);
  copy_shadow_drop(name);
  const struct copy_tex* e = copy_find(name);
  if (!e || e->attached || e->target != GL_TEXTURE_3D || level || x || y || z || !pixels) return;
  const struct copy_image base = e->levels ? e->base : e->images ? e->images[0] : (struct copy_image){0, 0, 0, 0, 0};
  const GLint texel = copy_texel_bytes(base.format, format, type);
  const size_t size = (size_t)w * (size_t)h * (size_t)d * (size_t)texel;
  if (!texel || base.w != w || base.h != h || base.d != d || !size || size > (256u << 10)) return;
  GLint buffer = 0, alignment = 4, row = 0, height = 0, skip_rows = 0, skip_pixels = 0, skip_images = 0;
  glGetIntegerv(GL_PIXEL_UNPACK_BUFFER_BINDING, &buffer);
  glGetIntegerv(GL_UNPACK_ALIGNMENT, &alignment);
  glGetIntegerv(GL_UNPACK_ROW_LENGTH, &row);
  glGetIntegerv(GL_UNPACK_IMAGE_HEIGHT, &height);
  glGetIntegerv(GL_UNPACK_SKIP_ROWS, &skip_rows);
  glGetIntegerv(GL_UNPACK_SKIP_PIXELS, &skip_pixels);
  glGetIntegerv(GL_UNPACK_SKIP_IMAGES, &skip_images);
  if (buffer || row || height || skip_rows || skip_pixels || skip_images || alignment <= 0 ||
      ((size_t)w * (size_t)texel) % (size_t)alignment)
    return;
  struct copy_shadow* shadow = NULL;
  for (int i = 0; i < 8 && !shadow; i++)
    if (!g_copy_shadows[i].name) shadow = &g_copy_shadows[i];
  if (!shadow) {
    shadow = &g_copy_shadows[g_copy_shadow_next++ & 7];
    shadow->name = 0;
    g_copy_shadow_count--;
  }
  if (shadow->capacity < size) {
    unsigned char* data = realloc(shadow->data, size);
    if (!data) return;
    shadow->data = data;
    shadow->capacity = size;
  }
  memcpy(shadow->data, pixels, size);
  shadow->name = name;
  shadow->format = format;
  shadow->type = type;
  shadow->w = w;
  shadow->h = h;
  shadow->d = d;
  shadow->size = size;
  g_copy_shadow_count++;
}

static void copy_forward(const struct copy_shadow* shadow, const struct copy_side* s, const struct copy_side* t, GLsizei w,
                         GLsizei h, GLsizei d) {
  struct unpack_state u;
  GLint bound = 0;
  glGetIntegerv(GL_PIXEL_UNPACK_BUFFER_BINDING, &u.buffer);
  unpack_tight(&u);
  glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
  glPixelStorei(GL_UNPACK_ROW_LENGTH, shadow->w);
  glPixelStorei(GL_UNPACK_IMAGE_HEIGHT, shadow->h);
  glPixelStorei(GL_UNPACK_SKIP_PIXELS, s->x);
  glPixelStorei(GL_UNPACK_SKIP_ROWS, s->y);
  glPixelStorei(GL_UNPACK_SKIP_IMAGES, s->z);
  glGetIntegerv(texture_binding(t->target), &bound);
  glBindTexture(t->target, t->name);
  g_tex_nested = 1;
  glTexSubImage3D(t->target, t->level, t->x, t->y, t->z, w, h, d, shadow->format, shadow->type, shadow->data);
  g_tex_nested = 0;
  glBindTexture(t->target, (GLuint)bound);
  unpack_restore(&u);
}

static int copy_complete(const struct copy_tex* e) {
  GLint bound = 0, base = 0, max = 0, filter = 0;
  glGetIntegerv(texture_binding(e->target), &bound);
  glBindTexture(e->target, e->name);
  glGetTexParameteriv(e->target, GL_TEXTURE_BASE_LEVEL, &base);
  glGetTexParameteriv(e->target, GL_TEXTURE_MAX_LEVEL, &max);
  glGetTexParameteriv(e->target, GL_TEXTURE_MIN_FILTER, &filter);
  glBindTexture(e->target, (GLuint)bound);
  if (base < 0 || base >= kCopyLevels || max < base) return 0;
  const struct copy_image* b = &e->images[base * kCopyFaces];
  const int faces = e->target == GL_TEXTURE_CUBE_MAP ? kCopyFaces : 1;
  const GLint top = filter == GL_NEAREST || filter == GL_LINEAR ? base : copy_top(b, e->target, base, max);
  if (b->w <= 0 || b->h <= 0 || b->d <= 0 || (faces > 1 && b->w != b->h) || top >= kCopyLevels) return 0;
  for (GLint level = base; level <= top; level++)
    for (int f = 0; f < faces; f++) {
      const struct copy_image* m = &e->images[level * kCopyFaces + f];
      if (m->format != b->format || m->w != copy_half(b->w, level - base) || m->h != copy_half(b->h, level - base) ||
          m->d != (e->target == GL_TEXTURE_3D ? copy_half(b->d, level - base) : b->d))
        return 0;
    }
  return 1;
}

static GLenum copy_check(struct copy_side* s, const char** refused) {
  cube_face_target(&s->target, &s->z);
  switch (s->target) {
    case GL_RENDERBUFFER: {
      GLint bound = 0, format = 0, w = 0, h = 0;
      if (!glIsRenderbuffer(s->name)) return GL_INVALID_VALUE;
      glGetIntegerv(GL_RENDERBUFFER_BINDING, &bound);
      glBindRenderbuffer(GL_RENDERBUFFER, s->name);
      glGetRenderbufferParameteriv(GL_RENDERBUFFER, GL_RENDERBUFFER_INTERNAL_FORMAT, &format);
      glGetRenderbufferParameteriv(GL_RENDERBUFFER, GL_RENDERBUFFER_WIDTH, &w);
      glGetRenderbufferParameteriv(GL_RENDERBUFFER, GL_RENDERBUFFER_HEIGHT, &h);
      glGetRenderbufferParameteriv(GL_RENDERBUFFER, GL_RENDERBUFFER_SAMPLES, &s->samples);
      glBindRenderbuffer(GL_RENDERBUFFER, (GLuint)bound);
      s->image = (struct copy_image){w, h, 1, (GLenum)format, (GLenum)format};
      return s->level ? GL_INVALID_VALUE : 0;
    }
    case GL_TEXTURE_2D: case GL_TEXTURE_3D: case GL_TEXTURE_2D_ARRAY: case GL_TEXTURE_CUBE_MAP:
    case GL_TEXTURE_CUBE_MAP_ARRAY: case GL_TEXTURE_2D_MULTISAMPLE: case GL_TEXTURE_2D_MULTISAMPLE_ARRAY:
      break;
    default:
      return GL_INVALID_ENUM;
  }
  const struct copy_tex* e = copy_find(s->name);
  if (!e) {
    if (!glIsTexture(s->name)) return GL_INVALID_VALUE;
    *refused = "the bridge doesn't know that texture";
    return GL_INVALID_OPERATION;
  }
  if (e->target != s->target) return GL_INVALID_ENUM;
  if (s->level < 0 || s->level >= (e->levels ? e->levels : kCopyLevels)) return GL_INVALID_VALUE;
  if (e->levels) {
    s->image = e->base;
    s->image.w = copy_half(e->base.w, s->level);
    s->image.h = copy_half(e->base.h, s->level);
    s->image.d = e->target == GL_TEXTURE_3D ? copy_half(e->base.d, s->level)
               : e->target == GL_TEXTURE_CUBE_MAP ? kCopyFaces : e->base.d;
    return 0;
  }
  s->image = e->images[s->level * kCopyFaces];
  if (s->image.w <= 0 || s->image.h <= 0 || s->image.d <= 0) return GL_INVALID_VALUE;
  if (e->target == GL_TEXTURE_CUBE_MAP) s->image.d = kCopyFaces;
  return copy_complete(e) ? 0 : GL_INVALID_OPERATION;
}

static int copy_inside(const struct copy_side* s, GLsizei w, GLsizei h, GLsizei d) {
  return s->x >= 0 && s->y >= 0 && s->z >= 0 && (long long)s->x + w <= s->image.w &&
         (long long)s->y + h <= s->image.h && (long long)s->z + d <= s->image.d;
}

static int copy_aligned(const struct copy_side* s, GLsizei w, GLsizei h) {
  int decoder;
  if (!gles_etc_storage_format(s->image.format, &decoder)) return 1;
  return s->x % 4 == 0 && s->y % 4 == 0 && (w % 4 == 0 || s->x + w == s->image.w) &&
         (h % 4 == 0 || s->y + h == s->image.h);
}

static GLenum copy_face(const struct copy_side* s, GLint slice) {
  return s->target == GL_TEXTURE_CUBE_MAP ? GL_TEXTURE_CUBE_MAP_POSITIVE_X + (GLenum)(s->z + slice) : s->target;
}

static void copy_attach(GLenum framebuffer, const struct copy_side* s, GLint slice) {
  if (s->target == GL_RENDERBUFFER)
    glFramebufferRenderbuffer(framebuffer, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, s->name);
  else if (s->target == GL_TEXTURE_2D || s->target == GL_TEXTURE_CUBE_MAP)
    glFramebufferTexture2D(framebuffer, GL_COLOR_ATTACHMENT0, copy_face(s, slice), s->name, s->level);
  else
    glFramebufferTextureLayer(framebuffer, GL_COLOR_ATTACHMENT0, s->name, s->level, s->z + slice);
}

static GLenum copy_run(const struct copy_side* s, const struct copy_side* t, GLsizei w, GLsizei h, GLsizei d) {
  const int srgb = t->image.storage == GL_SRGB8_ALPHA8 || t->image.storage == GL_SRGB8;
  const int blit = !srgb || t->target == GL_RENDERBUFFER;
  const GLboolean scissor = blit && glIsEnabled(GL_SCISSOR_TEST);
  const GLboolean discard = glIsEnabled(GL_RASTERIZER_DISCARD);
  const GLboolean encode = !blit || !srgb || !(g_copy_srgb_control || g_window_srgb) || glIsEnabled(GL_FRAMEBUFFER_SRGB_EXT);
  GLint read = 0, kept = 0;
  GLuint framebuffers[2] = {0, 0};
  glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &read);
  glGetIntegerv(blit ? GL_DRAW_FRAMEBUFFER_BINDING : texture_binding(t->target), &kept);
  glGenFramebuffers(blit ? 2 : 1, framebuffers);
  glBindFramebuffer(GL_READ_FRAMEBUFFER, framebuffers[0]);
  if (blit) {
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, framebuffers[1]);
    if (scissor) glDisable(GL_SCISSOR_TEST);
    if (!encode) glEnable(GL_FRAMEBUFFER_SRGB_EXT);
  } else {
    glBindTexture(t->target, t->name);
  }
  if (discard) glDisable(GL_RASTERIZER_DISCARD);
  GLenum status = GL_FRAMEBUFFER_COMPLETE;
  for (GLsizei i = 0; i < d; i++) {
    copy_attach(GL_READ_FRAMEBUFFER, s, i);
    if (blit) copy_attach(GL_DRAW_FRAMEBUFFER, t, i);
    if (i == 0) {
      status = glCheckFramebufferStatus(GL_READ_FRAMEBUFFER);
      if (blit && status == GL_FRAMEBUFFER_COMPLETE) status = glCheckFramebufferStatus(GL_DRAW_FRAMEBUFFER);
      if (status != GL_FRAMEBUFFER_COMPLETE) break;
    }
    if (blit)
      glBlitFramebuffer(s->x, s->y, s->x + w, s->y + h, t->x, t->y, t->x + w, t->y + h, GL_COLOR_BUFFER_BIT, GL_NEAREST);
    else if (t->target == GL_TEXTURE_2D || t->target == GL_TEXTURE_CUBE_MAP)
      glCopyTexSubImage2D(copy_face(t, i), t->level, t->x, t->y, s->x, s->y, w, h);
    else
      glCopyTexSubImage3D(t->target, t->level, t->x, t->y, t->z + i, s->x, s->y, w, h);
  }
  if (discard) glEnable(GL_RASTERIZER_DISCARD);
  if (blit) {
    if (scissor) glEnable(GL_SCISSOR_TEST);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, (GLuint)kept);
    if (!encode) glDisable(GL_FRAMEBUFFER_SRGB_EXT);
  } else {
    glBindTexture(t->target, (GLuint)kept);
  }
  glBindFramebuffer(GL_READ_FRAMEBUFFER, (GLuint)read);
  glDeleteFramebuffers(blit ? 2 : 1, framebuffers);
  return status;
}

static GLenum copy_through(const struct copy_side* s, const struct copy_side* t, GLsizei w, GLsizei h, GLsizei d) {
  GLuint scratch = 0;
  GLint bound = 0;
  glGenTextures(1, &scratch);
  glGetIntegerv(GL_TEXTURE_BINDING_2D_ARRAY, &bound);
  glBindTexture(GL_TEXTURE_2D_ARRAY, scratch);
  g_tex_nested = 1;
  glTexStorage3D(GL_TEXTURE_2D_ARRAY, 1, s->image.storage, w, h, d);
  g_tex_nested = 0;
  glBindTexture(GL_TEXTURE_2D_ARRAY, (GLuint)bound);
  const struct copy_side m = {scratch, GL_TEXTURE_2D_ARRAY, 0, 0, 0, 0, {w, h, d, s->image.format, s->image.storage}, 0};
  GLenum status = copy_run(s, &m, w, h, d);
  if (status == GL_FRAMEBUFFER_COMPLETE) status = copy_run(&m, t, w, h, d);
  glDeleteTextures(1, &scratch);
  return status;
}

static void copy_emulated(GLuint src, GLenum src_target, GLint src_level, GLint src_x, GLint src_y, GLint src_z,
                          GLuint dst, GLenum dst_target, GLint dst_level, GLint dst_x, GLint dst_y, GLint dst_z,
                          GLsizei w, GLsizei h, GLsizei d) {
  static int logged;
  const unsigned long long start = tex_stats_enabled() ? tex_now_ns() : 0;
  struct copy_side s = {src, src_target, src_level, src_x, src_y, src_z, {0, 0, 0, 0, 0}, 0};
  struct copy_side t = {dst, dst_target, dst_level, dst_x, dst_y, dst_z, {0, 0, 0, 0, 0}, 0};
  const char* refused = NULL;
  GLenum error = w < 0 || h < 0 || d < 0 ? GL_INVALID_VALUE : copy_check(&s, &refused);
  if (!error) error = copy_check(&t, &refused);
  if (!error && (s.image.format != t.image.format || s.image.storage != t.image.storage)) {
    refused = "the formats differ";
    error = GL_INVALID_OPERATION;
  }
  if (!error && s.samples != t.samples) error = GL_INVALID_OPERATION;
  if (!error && (!copy_inside(&s, w, h, d) || !copy_inside(&t, w, h, d) || !copy_aligned(&s, w, h) ||
                 !copy_aligned(&t, w, h)))
    error = GL_INVALID_VALUE;
  if (!error && s.samples) {
    refused = "multisampled";
    error = GL_INVALID_OPERATION;
  }
  if (!error && w && h && d) {
    const int same = s.name == t.name && s.target == t.target && s.level == t.level;
    const struct copy_shadow* shadow =
        s.target == GL_TEXTURE_3D && s.level == 0 && s.name != t.name &&
                (t.target == GL_TEXTURE_3D || t.target == GL_TEXTURE_2D_ARRAY)
            ? copy_shadow_of(s.name)
            : NULL;
    copy_shadow_drop(t.name);
    if (shadow) {
      copy_forward(shadow, &s, &t, w, h, d);
    } else {
      g_copy_internal = 1;
      const GLenum status = same ? copy_through(&s, &t, w, h, d) : copy_run(&s, &t, w, h, d);
      g_copy_internal = 0;
      if (status != GL_FRAMEBUFFER_COMPLETE) {
        refused = "the driver can't put it in a framebuffer";
        error = GL_INVALID_OPERATION;
      }
    }
  }
  if (refused && logged < 16) {
    logged++;
    fprintf(stderr, "[gles] copy image: 0x%04x to 0x%04x is not copied, %s\n", s.image.format, t.image.format, refused);
  }
  if (error == GL_INVALID_ENUM) glHint(0, GL_DONT_CARE);
  else if (error == GL_INVALID_VALUE) raise_invalid_value();
  else if (error) raise_invalid_operation();
  else if (start) tex_note(kCallCopyImage, (unsigned long long)w * (unsigned long long)h * (unsigned long long)d * 4, start);
}

void gles_copy_image_sub_data(void (BRIDGE_MS* real)(GLuint, GLenum, GLint, GLint, GLint, GLint, GLuint, GLenum, GLint,
                                                     GLint, GLint, GLint, GLsizei, GLsizei, GLsizei),
                              GLuint src, GLenum src_target, GLint src_level, GLint src_x, GLint src_y, GLint src_z,
                              GLuint dst, GLenum dst_target, GLint dst_level, GLint dst_x, GLint dst_y, GLint dst_z,
                              GLsizei width, GLsizei height, GLsizei depth) {
  if (copy_emulating()) {
    copy_emulated(src, src_target, src_level, src_x, src_y, src_z, dst, dst_target, dst_level, dst_x, dst_y, dst_z,
                  width, height, depth);
    return;
  }
  if (!real) {
    raise_invalid_operation();
    return;
  }
  cube_face_target(&src_target, &src_z);
  cube_face_target(&dst_target, &dst_z);
  real(src, src_target, src_level, src_x, src_y, src_z, dst, dst_target, dst_level, dst_x, dst_y, dst_z, width, height,
       depth);
}

void gles_copy_image_sub_data_core(void (BRIDGE_MS* real)(GLuint, GLenum, GLint, GLint, GLint, GLint, GLuint, GLenum,
                                                          GLint, GLint, GLint, GLint, GLsizei, GLsizei, GLsizei),
                                   GLuint src, GLenum src_target, GLint src_level, GLint src_x, GLint src_y,
                                   GLint src_z, GLuint dst, GLenum dst_target, GLint dst_level, GLint dst_x,
                                   GLint dst_y, GLint dst_z, GLsizei width, GLsizei height, GLsizei depth) {
  const int state = copy_state();
  if (state == kCopyExt)
    glCopyImageSubDataEXT(src, src_target, src_level, src_x, src_y, src_z, dst, dst_target, dst_level, dst_x, dst_y,
                          dst_z, width, height, depth);
  else if (state == kCopyOes)
    glCopyImageSubDataOES(src, src_target, src_level, src_x, src_y, src_z, dst, dst_target, dst_level, dst_x, dst_y,
                          dst_z, width, height, depth);
  else
    gles_copy_image_sub_data(real, src, src_target, src_level, src_x, src_y, src_z, dst, dst_target, dst_level, dst_x,
                             dst_y, dst_z, width, height, depth);
}

void gles_generate_mipmap(void (BRIDGE_MS* real)(GLenum), GLenum target) {
  if (g_etc_live && etc_format_of(bound_texture(target))) {
    raise_invalid_operation();
    return;
  }
  real(target);
  copy_track_mipmap(target);
}

void gles_framebuffer_texture_layer(void (BRIDGE_MS* real)(GLenum, GLenum, GLuint, GLint, GLint), GLenum target,
                                    GLenum attachment, GLuint texture, GLint level, GLint layer) {
  copy_track_attach(texture);
  real(target, attachment, texture, level, layer);
}

void gles_framebuffer_texture_3d_oes(void (BRIDGE_MS* real)(GLenum, GLenum, GLenum, GLuint, GLint, GLint), GLenum target,
                                     GLenum attachment, GLenum textarget, GLuint texture, GLint level, GLint z) {
  copy_track_attach(texture);
  real(target, attachment, textarget, texture, level, z);
}

void gles_bind_image_texture(void (BRIDGE_MS* real)(GLuint, GLuint, GLint, GLboolean, GLint, GLenum, GLenum), GLuint unit,
                             GLuint texture, GLint level, GLboolean layered, GLint layer, GLenum access, GLenum format) {
  copy_track_attach(texture);
  real(unit, texture, level, layered, layer, access, format);
}

void gles_copy_tex_sub_image_3d(void (BRIDGE_MS* real)(GLenum, GLint, GLint, GLint, GLint, GLint, GLint, GLsizei, GLsizei),
                                GLenum target, GLint level, GLint x, GLint y, GLint z, GLint src_x, GLint src_y, GLsizei w,
                                GLsizei h) {
  if (g_copy_shadow_count) copy_shadow_drop(bound_texture(target));
  real(target, level, x, y, z, src_x, src_y, w, h);
}

void gles_delete_textures(void (BRIDGE_MS* real)(GLsizei, const GLuint*), GLsizei n, const GLuint* textures) {
  if (g_etc_live && textures)
    for (GLsizei i = 0; i < n; i++) etc_set(textures[i], 0);
  copy_track_delete(n, textures);
  real(n, textures);
}

static void (BRIDGE_MS* g_get_level_iv)(GLenum, GLint, GLenum, GLint*);

static GLenum etc_level_format(void (BRIDGE_MS* real)(GLenum, GLint, GLenum, GLint*), GLenum target, GLint level) {
  if (!g_etc_live) return 0;
  const GLenum format = etc_format_of(bound_texture(target));
  if (!format) return 0;
  int decoder;
  GLint internal = 0;
  real(target, level, GL_TEXTURE_INTERNAL_FORMAT, &internal);
  return (GLenum)internal == gles_etc_storage_format(format, &decoder) ? format : 0;
}

void gles_get_tex_level_parameteriv(void (BRIDGE_MS* real)(GLenum, GLint, GLenum, GLint*), GLenum target, GLint level,
                                    GLenum pname, GLint* params) {
  real(target, level, pname, params);
  if (!params || (pname != GL_TEXTURE_COMPRESSED && pname != GL_TEXTURE_INTERNAL_FORMAT)) return;
  const GLenum format = etc_level_format(real, target, level);
  if (format) *params = pname == GL_TEXTURE_COMPRESSED ? GL_TRUE : (GLint)format;
}

void gles_get_tex_level_parameterfv(void (BRIDGE_MS* real)(GLenum, GLint, GLenum, GLfloat*), GLenum target,
                                    GLint level, GLenum pname, GLfloat* params) {
  real(target, level, pname, params);
  if (!params || !g_get_level_iv || (pname != GL_TEXTURE_COMPRESSED && pname != GL_TEXTURE_INTERNAL_FORMAT)) return;
  const GLenum format = etc_level_format(g_get_level_iv, target, level);
  if (format) *params = pname == GL_TEXTURE_COMPRESSED ? 1.0f : (GLfloat)format;
}

struct debug_target {
  GLDEBUGPROC proc;
  const void* user;
  struct debug_target* next;
};

static struct debug_target* g_debug_targets;
static void (BRIDGE_MS* g_real_debug_callback)(void*, const void*);
static void (BRIDGE_MS* g_real_debug_callback_khr)(void*, const void*);

static BRIDGE_MS void debug_trampoline(GLenum source, GLenum type, GLuint id, GLenum severity, GLsizei length,
                                       const GLchar* message, const void* user) {
  const struct debug_target* target = user;
  if (!target) return;
  bridge_attach();
  target->proc(source, type, id, severity, length, message, target->user);
}

static const struct debug_target* debug_target_for(GLDEBUGPROC proc, const void* user) {
  static volatile int lock;
  while (__atomic_exchange_n(&lock, 1, __ATOMIC_ACQUIRE)) {
  }
  struct debug_target* target = g_debug_targets;
  while (target && (target->proc != proc || target->user != user)) target = target->next;
  if (!target && (target = malloc(sizeof *target)) != NULL) {
    target->proc = proc;
    target->user = user;
    target->next = g_debug_targets;
    g_debug_targets = target;
  }
  __atomic_store_n(&lock, 0, __ATOMIC_RELEASE);
  return target;
}

static void (BRIDGE_MS* g_real_disable_attrib)(GLuint);
static void (BRIDGE_MS* g_real_get_attrib_iv)(GLuint, GLenum, GLint*);
static GLuint g_attrib_limit;
static uint32_t g_attrib_driver;
static uint32_t g_attrib_wanted;
#ifdef BLOX7_GLES_ATTRIB_AB
BRIDGE_EXPORT volatile int gles_attrib_ab = 1;
#define ATTRIB_SHADOW gles_attrib_ab
#else
#define ATTRIB_SHADOW 1
#endif

static void attrib_read_back(void) {
  g_attrib_driver = 0;
  for (GLuint i = 0; i < g_attrib_limit; i++) {
    GLint on = 0;
    g_real_get_attrib_iv(i, GL_VERTEX_ATTRIB_ARRAY_ENABLED, &on);
    if (on) g_attrib_driver |= 1u << i;
  }
  g_attrib_wanted = g_attrib_driver;
}

void gles_attrib_flush(void) {
  uint32_t pending = g_attrib_driver & ~g_attrib_wanted;
  if (__builtin_expect(pending == 0, 1)) return;
  g_attrib_driver = g_attrib_wanted;
  while (pending) {
    const unsigned index = (unsigned)__builtin_ctz(pending);
    pending &= pending - 1;
    g_real_disable_attrib(index);
  }
}

void gles_attrib_current(void) {
  g_anisotropy_most = -1;
  g_attrib_limit = 0;
  g_attrib_driver = 0;
  g_attrib_wanted = 0;
  if (!g_real_get_string || !g_real_get_integerv || !g_real_disable_attrib || !g_real_get_attrib_iv) return;
  const char* renderer = (const char*)g_real_get_string(GL_RENDERER);
  if (!renderer || !strstr(renderer, "ANGLE")) return;
  GLint limit = 0;
  g_real_get_integerv(GL_MAX_VERTEX_ATTRIBS, &limit);
  g_attrib_limit = limit <= 0 ? 0 : limit > 32 ? 32 : (GLuint)limit;
  attrib_read_back();
}

void gles_enable_vertex_attrib_array(void (BRIDGE_MS* real)(GLuint), GLuint index) {
  if (index < g_attrib_limit) {
    const uint32_t bit = 1u << index;
    g_attrib_wanted |= bit;
    if (ATTRIB_SHADOW && (g_attrib_driver & bit)) return;
    g_attrib_driver |= bit;
  }
  real(index);
}

void gles_disable_vertex_attrib_array(void (BRIDGE_MS* real)(GLuint), GLuint index) {
  if (index < g_attrib_limit) {
    const uint32_t bit = 1u << index;
    g_attrib_wanted &= ~bit;
    if (ATTRIB_SHADOW) return;
    g_attrib_driver &= ~bit;
  }
  real(index);
}

void gles_bind_vertex_array(void (BRIDGE_MS* real)(GLuint), GLuint array) {
  gles_attrib_flush();
  real(array);
  if (g_attrib_limit) attrib_read_back();
}

void gles_delete_vertex_arrays(void (BRIDGE_MS* real)(GLsizei, const GLuint*), GLsizei n, const GLuint* arrays) {
  gles_attrib_flush();
  real(n, arrays);
  if (g_attrib_limit) attrib_read_back();
}

int gles_program_cache(const char* dir) {
  static int off = -1, forced = 0;
  if (off < 0) {
    const char* value = getenv("BLOX7_GL_PROGRAM_CACHE");
    off = value && (strcmp(value, "0") == 0 || strcmp(value, "false") == 0 || strcmp(value, "FALSE") == 0);
    forced = value && (strcmp(value, "1") == 0 || strcmp(value, "true") == 0 || strcmp(value, "TRUE") == 0);
  }
  prog_reset();
  if (off || !dir || !dir[0] || strlen(dir) >= sizeof g_prog_dir || !g_real_get_string || !g_real_get_integerv ||
      !g_real_program_binary || !g_real_get_program_binary || !g_real_program_parameteri || !g_real_get_programiv)
    return 0;
  const char* vendor = (const char*)g_real_get_string(GL_VENDOR);
  const char* renderer = (const char*)g_real_get_string(GL_RENDERER);
  const char* version = (const char*)g_real_get_string(GL_VERSION);
  GLint count = 0, formats[64];
  if (!vendor || !renderer || !version || strstr(renderer, "ANGLE") || (!forced && !strstr(vendor, "Intel"))) return 0;
  g_real_get_integerv(GL_NUM_PROGRAM_BINARY_FORMATS, &count);
  if (count <= 0 || count > 64) return 0;
  g_real_get_integerv(GL_PROGRAM_BINARY_FORMATS, formats);
  char partial[sizeof g_prog_dir];
  for (size_t i = 1; dir[i - 1]; i++) {
    if (dir[i] == '/' || dir[i] == '\0') {
      memcpy(partial, dir, i);
      partial[i] = '\0';
      mkdir(partial, 0755);
    }
  }
  struct stat st;
  if (stat(dir, &st) != 0 || !S_ISDIR(st.st_mode)) return 0;
  struct prog_hash h = {0};
  prog_feed(&h, kProgVersion, sizeof kProgVersion);
  prog_feed(&h, vendor, strlen(vendor) + 1);
  prog_feed(&h, renderer, strlen(renderer) + 1);
  prog_feed(&h, version, strlen(version) + 1);
  prog_feed(&h, formats, (size_t)count * sizeof *formats);
  prog_done(&h, g_prog_device);
  memcpy(g_prog_formats, formats, (size_t)count * sizeof *formats);
  g_prog_format_count = count;
  snprintf(g_prog_dir, sizeof g_prog_dir, "%s", dir);
  g_prog_on = 1;
  return 1;
}

void gles_bridge_resolve_manual(void* (*lookup)(const char*)) {
  g_real_disable_attrib = (void (BRIDGE_MS*)(GLuint))lookup("glDisableVertexAttribArray");
  g_real_get_attrib_iv = (void (BRIDGE_MS*)(GLuint, GLenum, GLint*))lookup("glGetVertexAttribiv");
  g_real_debug_callback = (void (BRIDGE_MS*)(void*, const void*))lookup("glDebugMessageCallback");
  g_real_debug_callback_khr = (void (BRIDGE_MS*)(void*, const void*))lookup("glDebugMessageCallbackKHR");
  g_get_level_iv = (void (BRIDGE_MS*)(GLenum, GLint, GLenum, GLint*))lookup("glGetTexLevelParameteriv");
  g_real_get_string = (const GLubyte* (BRIDGE_MS*)(GLenum))lookup("glGetString");
  g_real_get_integerv = (void (BRIDGE_MS*)(GLenum, GLint*))lookup("glGetIntegerv");
  g_real_clip_control = (void (BRIDGE_MS*)(GLenum, GLenum))lookup("glClipControlEXT");
  if (!g_real_clip_control) g_real_clip_control = (void (BRIDGE_MS*)(GLenum, GLenum))lookup("glClipControl");
  g_real_insert_marker = (void (BRIDGE_MS*)(GLsizei, const GLchar*))lookup("glInsertEventMarkerEXT");
  g_real_push_marker = (void (BRIDGE_MS*)(GLsizei, const GLchar*))lookup("glPushGroupMarkerEXT");
  g_real_pop_marker = (void (BRIDGE_MS*)(void))lookup("glPopGroupMarkerEXT");
  g_real_program_binary = (void (BRIDGE_MS*)(GLuint, GLenum, const void*, GLsizei))lookup("glProgramBinary");
  g_real_get_program_binary = (void (BRIDGE_MS*)(GLuint, GLsizei, GLsizei*, GLenum*, void*))lookup("glGetProgramBinary");
  g_real_program_parameteri = (void (BRIDGE_MS*)(GLuint, GLenum, GLint))lookup("glProgramParameteri");
  g_real_get_programiv = (void (BRIDGE_MS*)(GLuint, GLenum, GLint*))lookup("glGetProgramiv");
}

static void set_debug_callback(void (BRIDGE_MS* real)(void*, const void*), GLDEBUGPROC callback, const void* user) {
  if (!real) real = g_real_debug_callback ? g_real_debug_callback : g_real_debug_callback_khr;
  if (!real) return;
  const struct debug_target* target = callback ? debug_target_for(callback, user) : NULL;
  real(target ? (void*)debug_trampoline : NULL, target ? (const void*)target : user);
}

BRIDGE_EXPORT void GL_APIENTRY glDebugMessageCallback(GLDEBUGPROC callback, const void* user) {
  set_debug_callback(g_real_debug_callback, callback, user);
}

BRIDGE_EXPORT void GL_APIENTRY glDebugMessageCallbackKHR(GLDEBUGPROCKHR callback, const void* user) {
  set_debug_callback(g_real_debug_callback_khr, (GLDEBUGPROC)callback, user);
}

void gles_get_pointerv(void (BRIDGE_MS* real)(GLenum, void**), GLenum pname, void** params) {
  if (!params || (pname != GL_DEBUG_CALLBACK_FUNCTION && pname != GL_DEBUG_CALLBACK_USER_PARAM)) {
    real(pname, params);
    return;
  }
  void* function = NULL;
  void* user = NULL;
  real(GL_DEBUG_CALLBACK_FUNCTION, &function);
  real(GL_DEBUG_CALLBACK_USER_PARAM, &user);
  const struct debug_target* target = function == (void*)debug_trampoline ? user : NULL;
  if (pname == GL_DEBUG_CALLBACK_FUNCTION)
    *params = target ? (void*)target->proc : function;
  else
    *params = target ? (void*)target->user : user;
}

static int gles_refused(void) {
  int refused = 0;
  for (int i = 0; i < 8 && glGetError() != GL_NO_ERROR; i++) refused = 1;
  return refused;
}

enum { kTestGray = 18, kTestGrayAsSrgb = 75 };

static int gles_window_reads(int gray) {
  GLubyte pixel[4] = {0, 0, 0, 0};
  glClearColor((float)gray / 255.0f, (float)gray / 255.0f, (float)gray / 255.0f, 1.0f);
  glClear(GL_COLOR_BUFFER_BIT);
  glReadPixels(0, 0, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, pixel);
  return pixel[0] == pixel[1] && pixel[1] == pixel[2] ? pixel[0] : -1;
}

static int gles_encoded(int read) {
  return read > kTestGrayAsSrgb - 4 && read < kTestGrayAsSrgb + 4;
}

static void depth_window_current(void) {
  const char* choice = getenv("BLOX7_GL_UNIT_DEPTH");
  const char* list = g_real_get_string ? (const char*)g_real_get_string(GL_EXTENSIONS) : NULL;
  g_unit_depth = 0;
  if ((choice && strcmp(choice, "0") == 0) || !g_real_clip_control || !list || !has_extension(list, "GL_EXT_clip_control")) {
    fprintf(stderr, "[gles] depth runs from -1 to 1, surfaces close together can flicker far away\n");
    return;
  }
  gles_refused();
  g_real_clip_control(GL_LOWER_LEFT_EXT, GL_ZERO_TO_ONE_EXT);
  g_unit_depth = !gles_refused();
  fprintf(stderr, g_unit_depth ? "[gles] depth runs from 0 to 1\n" : "[gles] the driver refused depth from 0 to 1\n");
}

void gles_window_current(void) {
  if (g_window_checked) return;
  g_window_checked = 1;
  depth_window_current();
  GLint encoding = GL_LINEAR;
  GLenum attachment = GL_BACK;
  gles_refused();
  glGetFramebufferAttachmentParameteriv(GL_FRAMEBUFFER, GL_BACK, GL_FRAMEBUFFER_ATTACHMENT_COLOR_ENCODING, &encoding);
  if (gles_refused()) {
    attachment = GL_BACK_LEFT;
    glGetFramebufferAttachmentParameteriv(GL_FRAMEBUFFER, GL_BACK_LEFT, GL_FRAMEBUFFER_ATTACHMENT_COLOR_ENCODING, &encoding);
  }
  static const GLenum kWindowBits[4] = {GL_FRAMEBUFFER_ATTACHMENT_RED_SIZE, GL_FRAMEBUFFER_ATTACHMENT_GREEN_SIZE,
                                        GL_FRAMEBUFFER_ATTACHMENT_BLUE_SIZE, GL_FRAMEBUFFER_ATTACHMENT_ALPHA_SIZE};
  for (int i = 0; i < 4; i++)
    glGetFramebufferAttachmentParameteriv(GL_FRAMEBUFFER, attachment, kWindowBits[i], &g_window_format[i]);
  g_window_format[4] = encoding;
  if (gles_refused()) memset(g_window_format, 0, sizeof g_window_format);
  const int readable = gles_window_reads(255) == 255;
  const int before = readable ? gles_window_reads(kTestGray) : -1;
  if (encoding == GL_SRGB || gles_encoded(before)) {
    gles_refused();
    glDisable(GL_FRAMEBUFFER_SRGB_EXT);
    const int refused = gles_refused();
    const int after = readable ? gles_window_reads(kTestGray) : -1;
    g_window_srgb = !refused;
    fprintf(stderr,
            g_window_srgb && !gles_encoded(after)
                ? "[gles] the driver made the window sRGB, frames go to it as they are (%d read back as %d, %d now)\n"
                : "[gles] the driver made the window sRGB and can't turn that off, colors will look washed out (%d read back "
                  "as %d, %d now)\n",
            kTestGray, before, after);
  }
  glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
  glClear(GL_COLOR_BUFFER_BIT);
  gles_refused();
}

BRIDGE_EXPORT int blox7_gl_window_srgb(void) { return g_window_srgb; }

BRIDGE_EXPORT const int* blox7_gl_window_format(void) { return g_window_format; }

void gles_bind_framebuffer(void (BRIDGE_MS* real)(GLenum, GLuint), GLenum target, GLuint framebuffer) {
  real(target, framebuffer);
  if (!g_window_srgb || target == GL_READ_FRAMEBUFFER) return;
  if (framebuffer) glEnable(GL_FRAMEBUFFER_SRGB_EXT);
  else glDisable(GL_FRAMEBUFFER_SRGB_EXT);
}

void gles_delete_framebuffers(void (BRIDGE_MS* real)(GLsizei, const GLuint*), GLsizei n, const GLuint* framebuffers) {
  real(n, framebuffers);
  if (!g_window_srgb) return;
  GLint bound = 0;
  glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &bound);
  if (!bound) glDisable(GL_FRAMEBUFFER_SRGB_EXT);
}
