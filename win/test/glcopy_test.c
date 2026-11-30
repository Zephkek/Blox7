#define GL_GLEXT_PROTOTYPES 1
#include <GLES3/gl32.h>
#include <GLES2/gl2ext.h>
#include <SDL3/SDL.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures, es32;
static uint32_t seed = 0x1234567u;

static void check(int ok, const char* what) {
  printf("%s: %s\n", ok ? "ok" : "FAILED", what);
  if (!ok) failures++;
}

static GLenum take_error(void) {
  const GLenum first = glGetError();
  while (glGetError() != GL_NO_ERROR) {
  }
  return first;
}

static void fill(void* data, size_t size) {
  unsigned char* bytes = data;
  for (size_t i = 0; i < size; i++) {
    seed ^= seed << 13;
    seed ^= seed >> 17;
    seed ^= seed << 5;
    bytes[i] = (unsigned char)seed;
  }
}

static GLsizei half(GLsizei size, int level) { return size >> level > 1 ? size >> level : 1; }

struct format {
  GLenum internal, format, type, read_format, read_type;
  int bytes, read_bytes;
};

static const struct format kRGBA8 = {GL_RGBA8, GL_RGBA, GL_UNSIGNED_BYTE, GL_RGBA, GL_UNSIGNED_BYTE, 4, 4};
static const struct format kRG8 = {GL_RG8, GL_RG, GL_UNSIGNED_BYTE, GL_RGBA, GL_UNSIGNED_BYTE, 2, 4};
static const struct format kRGB10A2 = {GL_RGB10_A2, GL_RGBA, GL_UNSIGNED_INT_2_10_10_10_REV, GL_RGBA,
                                       GL_UNSIGNED_INT_2_10_10_10_REV, 4, 4};
static const struct format kRGBA8UI = {GL_RGBA8UI, GL_RGBA_INTEGER, GL_UNSIGNED_BYTE, GL_RGBA_INTEGER, GL_UNSIGNED_INT, 4,
                                       16};
static const struct format kRGBA16F = {GL_RGBA16F, GL_RGBA, GL_HALF_FLOAT, GL_RGBA, GL_FLOAT, 8, 16};
static const struct format kSRGB8A8 = {GL_SRGB8_ALPHA8, GL_RGBA, GL_UNSIGNED_BYTE, GL_RGBA, GL_UNSIGNED_BYTE, 4, 4};

static void* read_image(GLenum target, GLuint name, GLint level, GLint layer, GLsizei w, GLsizei h,
                        const struct format* f) {
  void* out = calloc((size_t)w * (size_t)h, (size_t)f->read_bytes);
  GLuint reader = 0;
  glGenFramebuffers(1, &reader);
  glBindFramebuffer(GL_READ_FRAMEBUFFER, reader);
  if (target == GL_RENDERBUFFER)
    glFramebufferRenderbuffer(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, name);
  else if (target == GL_TEXTURE_2D)
    glFramebufferTexture2D(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, name, level);
  else if (target == GL_TEXTURE_CUBE_MAP)
    glFramebufferTexture2D(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_CUBE_MAP_POSITIVE_X + (GLenum)layer,
                           name, level);
  else
    glFramebufferTextureLayer(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, name, level, layer);
  glPixelStorei(GL_PACK_ALIGNMENT, 1);
  glReadPixels(0, 0, w, h, f->read_format, f->read_type, out);
  glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);
  glDeleteFramebuffers(1, &reader);
  return out;
}

static int same_region(const unsigned char* a, GLsizei aw, int ax, int ay, const unsigned char* b, GLsizei bw, int bx,
                       int by, GLsizei w, GLsizei h, int bytes) {
  for (GLsizei y = 0; y < h; y++)
    if (memcmp(a + ((size_t)(ay + y) * (size_t)aw + (size_t)ax) * (size_t)bytes,
               b + ((size_t)(by + y) * (size_t)bw + (size_t)bx) * (size_t)bytes, (size_t)w * (size_t)bytes) != 0)
      return 0;
  return 1;
}

static int same_level(GLenum st, GLuint s, GLint sl, GLenum dt, GLuint d, GLint dl, GLsizei w, GLsizei h, GLsizei layers,
                      const struct format* f) {
  int same = 1;
  for (GLsizei i = 0; i < layers && same; i++) {
    unsigned char* a = read_image(st, s, sl, i, w, h, f);
    unsigned char* b = read_image(dt, d, dl, i, w, h, f);
    same = memcmp(a, b, (size_t)w * (size_t)h * (size_t)f->read_bytes) == 0;
    free(a);
    free(b);
  }
  return same;
}

static GLuint storage(GLenum target, GLsizei levels, const struct format* f, GLsizei w, GLsizei h, GLsizei d) {
  GLuint name = 0;
  glGenTextures(1, &name);
  glBindTexture(target, name);
  if (target == GL_TEXTURE_3D || target == GL_TEXTURE_2D_ARRAY) glTexStorage3D(target, levels, f->internal, w, h, d);
  else glTexStorage2D(target, levels, f->internal, w, h);
  return name;
}

static void fill_levels(GLenum target, GLuint name, GLsizei levels, const struct format* f, GLsizei w, GLsizei h,
                        GLsizei d) {
  glBindTexture(target, name);
  glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
  for (int level = 0; level < levels; level++) {
    const GLsizei lw = half(w, level), lh = half(h, level);
    const GLsizei ld = target == GL_TEXTURE_3D ? half(d, level) : target == GL_TEXTURE_CUBE_MAP ? 6 : d;
    void* data = malloc((size_t)lw * (size_t)lh * (size_t)ld * (size_t)f->bytes);
    fill(data, (size_t)lw * (size_t)lh * (size_t)ld * (size_t)f->bytes);
    if (f->internal == GL_RGBA16F)
      for (size_t i = 0; i < (size_t)lw * (size_t)lh * (size_t)ld * 4; i++)
        ((uint16_t*)data)[i] = (uint16_t)((((uint16_t*)data)[i] & 0x37ff) | 0x0400);
    if (target == GL_TEXTURE_CUBE_MAP)
      for (int face = 0; face < 6; face++)
        glTexSubImage2D(GL_TEXTURE_CUBE_MAP_POSITIVE_X + (GLenum)face, level, 0, 0, lw, lh, f->format, f->type,
                        (unsigned char*)data + (size_t)face * (size_t)lw * (size_t)lh * (size_t)f->bytes);
    else if (target == GL_TEXTURE_2D)
      glTexSubImage2D(target, level, 0, 0, lw, lh, f->format, f->type, data);
    else
      glTexSubImage3D(target, level, 0, 0, 0, lw, lh, ld, f->format, f->type, data);
    free(data);
  }
  glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
}

static void advertising(void) {
  const char* list = (const char*)glGetString(GL_EXTENSIONS);
  int listed = 0, enumerated = 0;
  for (const char* p = list; p && (p = strstr(p, "GL_EXT_copy_image")) != NULL; p++)
    listed += (p == list || p[-1] == ' ') && (p[17] == ' ' || p[17] == '\0');
  GLint count = 0;
  GLint64 count64 = 0;
  GLfloat countf = 0;
  glGetIntegerv(GL_NUM_EXTENSIONS, &count);
  glGetInteger64v(GL_NUM_EXTENSIONS, &count64);
  glGetFloatv(GL_NUM_EXTENSIONS, &countf);
  GLint seen = 0;
  for (GLint i = 0; i < count; i++) {
    const char* name = (const char*)glGetStringi(GL_EXTENSIONS, (GLuint)i);
    seen += name != NULL;
    enumerated += name && strcmp(name, "GL_EXT_copy_image") == 0;
  }
  check(es32 || listed == 1, "GL_EXT_copy_image is listed once in glGetString (or the context is ES 3.2)");
  check(listed == enumerated, "glGetStringi lists GL_EXT_copy_image as often as glGetString");
  check(seen == count && count64 == count && countf == (GLfloat)count && take_error() == GL_NO_ERROR,
        "the three extension counts agree with glGetStringi");
  check(SDL_GL_GetProcAddress("glCopyImageSubData") && SDL_GL_GetProcAddress("glCopyImageSubDataEXT") &&
            SDL_GL_GetProcAddress("glCopyImageSubDataOES"),
        "the copy entry points resolve");
}

static void light_grid(const struct format* f, const char* what) {
  enum { kAtlas = 256, kLayers = 64, kBlock = 32, kSlices = 16 };
  GLuint atlas = storage(GL_TEXTURE_3D, 1, f, kAtlas, kAtlas, kLayers), staging[4];
  const size_t row = (size_t)kAtlas * (size_t)f->bytes, layer = row * kAtlas;
  unsigned char* model = calloc(layer * kLayers, 1);
  unsigned char* block = malloc((size_t)kBlock * kBlock * kSlices * (size_t)f->bytes);
  glBindTexture(GL_TEXTURE_3D, atlas);
  glTexSubImage3D(GL_TEXTURE_3D, 0, 0, 0, 0, kAtlas, kAtlas, kLayers, f->format, f->type, model);
  for (int i = 0; i < 4; i++) staging[i] = storage(GL_TEXTURE_3D, 1, f, kBlock, kBlock, kSlices);
  int n = 0;
  for (int z = 0; z < kLayers; z += kSlices)
    for (int y = 0; y < kAtlas; y += kBlock)
      for (int x = 0; x < kAtlas; x += kBlock, n++) {
        fill(block, (size_t)kBlock * kBlock * kSlices * (size_t)f->bytes);
        glBindTexture(GL_TEXTURE_3D, staging[n % 4]);
        glTexSubImage3D(GL_TEXTURE_3D, 0, 0, 0, 0, kBlock, kBlock, kSlices, f->format, f->type, block);
        glCopyImageSubData(staging[n % 4], GL_TEXTURE_3D, 0, 0, 0, 0, atlas, GL_TEXTURE_3D, 0, x, y, z, kBlock, kBlock,
                           kSlices);
        for (int s = 0; s < kSlices; s++)
          for (int r = 0; r < kBlock; r++)
            memcpy(model + (size_t)(z + s) * layer + (size_t)(y + r) * row + (size_t)x * (size_t)f->bytes,
                   block + ((size_t)s * kBlock + (size_t)r) * kBlock * (size_t)f->bytes, (size_t)kBlock * (size_t)f->bytes);
      }
  int same = take_error() == GL_NO_ERROR;
  for (int z = 0; z < kLayers && same; z++) {
    unsigned char* got = read_image(GL_TEXTURE_3D, atlas, 0, z, kAtlas, kAtlas, f);
    for (size_t p = 0; p < (size_t)kAtlas * kAtlas && same; p++)
      same = memcmp(got + p * 4, model + (size_t)z * layer + p * (size_t)f->bytes, (size_t)f->bytes) == 0;
    free(got);
  }
  check(same, what);
  free(model);
  free(block);
  glDeleteTextures(4, staging);
  glDeleteTextures(1, &atlas);
}

enum { kBoxW = 8, kBoxH = 8, kBoxD = 4, kAtlasW = 32, kAtlasH = 32, kAtlasD = 8 };

static GLuint box_texture(const struct format* f) { return storage(GL_TEXTURE_3D, 1, f, kBoxW, kBoxH, kBoxD); }

static void upload_box(GLuint texture, const void* data, const struct format* f) {
  glBindTexture(GL_TEXTURE_3D, texture);
  glTexSubImage3D(GL_TEXTURE_3D, 0, 0, 0, 0, kBoxW, kBoxH, kBoxD, f->format, f->type, data);
}

static void copy_box(GLuint src, GLuint dst) {
  glCopyImageSubData(src, GL_TEXTURE_3D, 0, 0, 0, 0, dst, GL_TEXTURE_3D, 0, 0, 0, 0, kBoxW, kBoxH, kBoxD);
}

static int box_landed(GLenum target, GLuint atlas, const unsigned char* model, const struct format* f, int sx, int sy, int sz,
                      int dx, int dy, int dz, GLsizei w, GLsizei h, GLsizei d) {
  int same = take_error() == GL_NO_ERROR;
  for (GLsizei z = 0; z < d && same; z++) {
    unsigned char* got = read_image(target, atlas, 0, dz + z, kAtlasW, kAtlasH, f);
    for (GLsizei y = 0; y < h && same; y++)
      for (GLsizei x = 0; x < w && same; x++)
        same = memcmp(model + (((size_t)(sz + z) * kBoxH + (size_t)(sy + y)) * kBoxW + (size_t)(sx + x)) * (size_t)f->bytes,
                      got + ((size_t)(dy + y) * kAtlasW + (size_t)(dx + x)) * (size_t)f->read_bytes, (size_t)f->bytes) == 0;
    free(got);
  }
  return same;
}

static int whole_box(GLuint atlas, const unsigned char* model) {
  return box_landed(GL_TEXTURE_3D, atlas, model, &kRGBA8, 0, 0, 0, 0, 0, 0, kBoxW, kBoxH, kBoxD);
}

static void unpack_wide(GLuint texture, unsigned char* wide, unsigned char* model) {
  fill(wide, (size_t)12 * kBoxH * kBoxD * 4);
  glPixelStorei(GL_UNPACK_ROW_LENGTH, 12);
  upload_box(texture, wide, &kRGBA8);
  glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
  for (size_t row = 0; row < (size_t)kBoxH * kBoxD; row++) memcpy(model + row * kBoxW * 4, wide + row * 12 * 4, kBoxW * 4);
}

static void staging_uploads(void) {
  const size_t size = (size_t)kBoxW * kBoxH * kBoxD * 4;
  unsigned char *a = malloc(size), *b = malloc(size), *model = malloc(size), *wide = malloc((size_t)12 * kBoxH * kBoxD * 4);
  GLuint atlas = storage(GL_TEXTURE_3D, 1, &kRGBA8, kAtlasW, kAtlasH, kAtlasD), staging = box_texture(&kRGBA8);

  fill(a, size);
  upload_box(staging, a, &kRGBA8);
  glCopyImageSubData(staging, GL_TEXTURE_3D, 0, 2, 1, 1, atlas, GL_TEXTURE_3D, 0, 10, 3, 4, 4, 5, 2);
  check(box_landed(GL_TEXTURE_3D, atlas, a, &kRGBA8, 2, 1, 1, 10, 3, 4, 4, 5, 2),
        "a box out of a whole staging upload lands where it belongs");

  fill(a, size);
  upload_box(staging, a, &kRGBA8);
  fill(b, 3 * 3 * 4);
  glTexSubImage3D(GL_TEXTURE_3D, 0, 1, 1, 1, 3, 3, 1, GL_RGBA, GL_UNSIGNED_BYTE, b);
  memcpy(model, a, size);
  for (size_t y = 0; y < 3; y++) memcpy(model + (((size_t)kBoxH + 1 + y) * kBoxW + 1) * 4, b + y * 12, 12);
  copy_box(staging, atlas);
  check(whole_box(atlas, model), "a partial upload after a whole one is copied as well");

  fill(a, size);
  upload_box(staging, a, &kRGBA8);
  GLuint framebuffer = 0;
  glGenFramebuffers(1, &framebuffer);
  glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
  glFramebufferTextureLayer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, staging, 0, 2);
  glViewport(0, 0, kBoxW, kBoxH);
  glClearColor(1.0f, 0.0f, 1.0f, 1.0f);
  glClear(GL_COLOR_BUFFER_BIT);
  glBindFramebuffer(GL_FRAMEBUFFER, 0);
  glDeleteFramebuffers(1, &framebuffer);
  memcpy(model, a, size);
  for (size_t i = 0; i < (size_t)kBoxW * kBoxH; i++) memcpy(model + ((size_t)2 * kBoxW * kBoxH + i) * 4, "\xff\x00\xff\xff", 4);
  copy_box(staging, atlas);
  check(whole_box(atlas, model), "a clear drawn into a staging texture is copied");

  GLuint wide_rows = box_texture(&kRGBA8);
  unpack_wide(wide_rows, wide, model);
  copy_box(wide_rows, atlas);
  check(whole_box(atlas, model), "an upload with a row length is copied");

  GLuint buffer = 0, from_buffer = box_texture(&kRGBA8);
  fill(a, size);
  glGenBuffers(1, &buffer);
  glBindBuffer(GL_PIXEL_UNPACK_BUFFER, buffer);
  glBufferData(GL_PIXEL_UNPACK_BUFFER, (GLsizeiptr)size, a, GL_STATIC_DRAW);
  upload_box(from_buffer, NULL, &kRGBA8);
  glBindBuffer(GL_PIXEL_UNPACK_BUFFER, 0);
  copy_box(from_buffer, atlas);
  check(whole_box(atlas, a), "an upload from a pixel buffer is copied");

  GLuint gone = box_texture(&kRGBA8);
  fill(a, size);
  upload_box(gone, a, &kRGBA8);
  glDeleteTextures(1, &gone);
  GLuint reborn = box_texture(&kRGBA8);
  unpack_wide(reborn, wide, model);
  copy_box(reborn, atlas);
  check(whole_box(atlas, model), reborn == gone ? "a deleted texture's upload never comes back under its reused name"
                                                : "a texture made after a deletion copies its own texels");

  GLuint respecified = 0;
  glGenTextures(1, &respecified);
  glBindTexture(GL_TEXTURE_3D, respecified);
  glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
  glTexImage3D(GL_TEXTURE_3D, 0, GL_RGBA8, kBoxW, kBoxH, kBoxD, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
  fill(a, size);
  upload_box(respecified, a, &kRGBA8);
  fill(b, size);
  glTexImage3D(GL_TEXTURE_3D, 0, GL_RGBA8, kBoxW, kBoxH, kBoxD, 0, GL_RGBA, GL_UNSIGNED_BYTE, b);
  copy_box(respecified, atlas);
  check(whole_box(atlas, b), "a glTexImage3D after a whole upload replaces what is copied");

  GLuint source = 0, reader = 0, read_into = box_texture(&kRGBA8);
  fill(a, size);
  upload_box(read_into, a, &kRGBA8);
  fill(b, (size_t)kBoxW * kBoxH * 4);
  glGenTextures(1, &source);
  glBindTexture(GL_TEXTURE_2D, source);
  glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, kBoxW, kBoxH);
  glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, kBoxW, kBoxH, GL_RGBA, GL_UNSIGNED_BYTE, b);
  glGenFramebuffers(1, &reader);
  glBindFramebuffer(GL_READ_FRAMEBUFFER, reader);
  glFramebufferTexture2D(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, source, 0);
  glBindTexture(GL_TEXTURE_3D, read_into);
  glCopyTexSubImage3D(GL_TEXTURE_3D, 0, 0, 0, 1, 0, 0, kBoxW, kBoxH);
  glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);
  glDeleteFramebuffers(1, &reader);
  memcpy(model, a, size);
  memcpy(model + (size_t)kBoxW * kBoxH * 4, b, (size_t)kBoxW * kBoxH * 4);
  copy_box(read_into, atlas);
  check(whole_box(atlas, model), "a framebuffer copy into a staging texture is copied");

  GLuint other = storage(GL_TEXTURE_3D, 1, &kRGBA8, 2, 2, 2), pixels = 0, foreign = box_texture(&kRGBA8);
  fill(a, size);
  upload_box(foreign, a, &kRGBA8);
  glGenBuffers(1, &pixels);
  glBindBuffer(GL_PIXEL_UNPACK_BUFFER, pixels);
  glPixelStorei(GL_UNPACK_ALIGNMENT, 2);
  glPixelStorei(GL_UNPACK_SKIP_ROWS, 3);
  glActiveTexture(GL_TEXTURE1);
  glBindTexture(GL_TEXTURE_3D, other);
  copy_box(foreign, atlas);
  GLint alignment = 0, skip = 0, bound_buffer = 0, bound = 0, unit = 0;
  glGetIntegerv(GL_UNPACK_ALIGNMENT, &alignment);
  glGetIntegerv(GL_UNPACK_SKIP_ROWS, &skip);
  glGetIntegerv(GL_PIXEL_UNPACK_BUFFER_BINDING, &bound_buffer);
  glGetIntegerv(GL_TEXTURE_BINDING_3D, &bound);
  glGetIntegerv(GL_ACTIVE_TEXTURE, &unit);
  check(alignment == 2 && skip == 3 && bound_buffer == (GLint)pixels && bound == (GLint)other && unit == GL_TEXTURE1,
        "a copy out of an upload leaves unpack state, the pixel buffer and the texture binding alone");
  glBindBuffer(GL_PIXEL_UNPACK_BUFFER, 0);
  glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
  glPixelStorei(GL_UNPACK_SKIP_ROWS, 0);
  glActiveTexture(GL_TEXTURE0);
  check(whole_box(atlas, a), "and still copies the right texels");

  GLuint layers = storage(GL_TEXTURE_2D_ARRAY, 1, &kRGBA8, kAtlasW, kAtlasH, kAtlasD), into_layers = box_texture(&kRGBA8);
  fill(a, size);
  upload_box(into_layers, a, &kRGBA8);
  glCopyImageSubData(into_layers, GL_TEXTURE_3D, 0, 1, 2, 0, layers, GL_TEXTURE_2D_ARRAY, 0, 20, 9, 3, 6, 5, 3);
  check(box_landed(GL_TEXTURE_2D_ARRAY, layers, a, &kRGBA8, 1, 2, 0, 20, 9, 3, 6, 5, 3),
        "a box out of a staging upload lands in a 2D array");

  GLuint rg_atlas = storage(GL_TEXTURE_3D, 1, &kRG8, kAtlasW, kAtlasH, kAtlasD), rg = box_texture(&kRG8);
  fill(a, size / 2);
  upload_box(rg, a, &kRG8);
  glCopyImageSubData(rg, GL_TEXTURE_3D, 0, 0, 0, 0, rg_atlas, GL_TEXTURE_3D, 0, 5, 6, 2, kBoxW, kBoxH, kBoxD);
  check(box_landed(GL_TEXTURE_3D, rg_atlas, a, &kRG8, 0, 0, 0, 5, 6, 2, kBoxW, kBoxH, kBoxD),
        "rg8 boxes out of a staging upload land where they belong");

  GLuint all[12] = {atlas, staging, wide_rows, from_buffer, reborn, respecified, source, read_into, other, foreign, layers, rg};
  glDeleteTextures(12, all);
  glDeleteTextures(1, &rg_atlas);
  glDeleteBuffers(1, &buffer);
  glDeleteBuffers(1, &pixels);
  free(a);
  free(b);
  free(model);
  free(wide);
}

static void discard_copies(void) {
  GLuint a = storage(GL_TEXTURE_2D, 1, &kRGBA8, 16, 16, 1), b = storage(GL_TEXTURE_2D, 1, &kRGBA8, 16, 16, 1), rb = 0;
  GLuint drawn = storage(GL_TEXTURE_3D, 1, &kRGBA8, 8, 8, 4), into = storage(GL_TEXTURE_3D, 1, &kRGBA8, 8, 8, 4), fb = 0;
  fill_levels(GL_TEXTURE_2D, a, 1, &kRGBA8, 16, 16, 1);
  glGenRenderbuffers(1, &rb);
  glBindRenderbuffer(GL_RENDERBUFFER, rb);
  glRenderbufferStorage(GL_RENDERBUFFER, GL_RGBA8, 16, 16);
  glBindRenderbuffer(GL_RENDERBUFFER, 0);
  glGenFramebuffers(1, &fb);
  glBindFramebuffer(GL_FRAMEBUFFER, fb);
  glViewport(0, 0, 8, 8);
  for (int z = 0; z < 4; z++) {
    glFramebufferTextureLayer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, drawn, 0, z);
    glClearColor((float)z / 4.0f, 0.5f, 1.0f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);
  }
  glBindFramebuffer(GL_FRAMEBUFFER, 0);
  glDeleteFramebuffers(1, &fb);
  take_error();
  glEnable(GL_RASTERIZER_DISCARD);
  glCopyImageSubData(a, GL_TEXTURE_2D, 0, 0, 0, 0, b, GL_TEXTURE_2D, 0, 0, 0, 0, 16, 16, 1);
  glCopyImageSubData(a, GL_TEXTURE_2D, 0, 0, 0, 0, rb, GL_RENDERBUFFER, 0, 0, 0, 0, 16, 16, 1);
  glCopyImageSubData(drawn, GL_TEXTURE_3D, 0, 0, 0, 0, into, GL_TEXTURE_3D, 0, 0, 0, 0, 8, 8, 4);
  const GLboolean still = glIsEnabled(GL_RASTERIZER_DISCARD);
  glDisable(GL_RASTERIZER_DISCARD);
  int same = take_error() == GL_NO_ERROR && still;
  unsigned char* source = read_image(GL_TEXTURE_2D, a, 0, 0, 16, 16, &kRGBA8);
  unsigned char* texture = read_image(GL_TEXTURE_2D, b, 0, 0, 16, 16, &kRGBA8);
  unsigned char* renderbuffer = read_image(GL_RENDERBUFFER, rb, 0, 0, 16, 16, &kRGBA8);
  same = same && memcmp(source, texture, 16 * 16 * 4) == 0 && memcmp(source, renderbuffer, 16 * 16 * 4) == 0 &&
         same_level(GL_TEXTURE_3D, drawn, 0, GL_TEXTURE_3D, into, 0, 8, 8, 4, &kRGBA8);
  check(same, "copies land while rasterizer discard is on, and it stays on");
  free(source);
  free(texture);
  free(renderbuffer);
  GLuint all[4] = {a, b, drawn, into};
  glDeleteTextures(4, all);
  glDeleteRenderbuffers(1, &rb);
}

static void attached_before_storage(int fillers, const char* what) {
  const size_t size = (size_t)kBoxW * kBoxH * kBoxD * 4;
  unsigned char *a = malloc(size), *model = malloc(size);
  GLuint atlas = storage(GL_TEXTURE_3D, 1, &kRGBA8, kAtlasW, kAtlasH, kAtlasD), early = 0, framebuffer = 0;
  GLuint* filler = calloc((size_t)fillers + 1, sizeof *filler);
  glGenTextures(1, &early);
  glBindTexture(GL_TEXTURE_3D, early);
  glGenFramebuffers(1, &framebuffer);
  glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
  glFramebufferTextureLayer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, early, 0, 1);
  glBindFramebuffer(GL_FRAMEBUFFER, 0);
  if (fillers) glGenTextures(fillers, filler);
  for (int i = 0; i < fillers; i++) {
    glBindTexture(GL_TEXTURE_2D, filler[i]);
    glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, 1, 1);
  }
  glBindTexture(GL_TEXTURE_3D, early);
  glTexStorage3D(GL_TEXTURE_3D, 1, GL_RGBA8, kBoxW, kBoxH, kBoxD);
  fill(a, size);
  upload_box(early, a, &kRGBA8);
  glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
  const GLenum status = glCheckFramebufferStatus(GL_FRAMEBUFFER);
  glViewport(0, 0, kBoxW, kBoxH);
  glClearColor(1.0f, 0.0f, 0.0f, 1.0f);
  glClear(GL_COLOR_BUFFER_BIT);
  glBindFramebuffer(GL_FRAMEBUFFER, 0);
  memcpy(model, a, size);
  for (size_t i = 0; i < (size_t)kBoxW * kBoxH; i++) memcpy(model + ((size_t)kBoxW * kBoxH + i) * 4, "\xff\x00\x00\xff", 4);
  copy_box(early, atlas);
  check(status == GL_FRAMEBUFFER_COMPLETE && whole_box(atlas, model), what);
  glDeleteFramebuffers(1, &framebuffer);
  if (fillers) glDeleteTextures(fillers, filler);
  glDeleteTextures(1, &early);
  glDeleteTextures(1, &atlas);
  free(filler);
  free(a);
  free(model);
}

static void refused_uploads(void) {
  const size_t size = (size_t)kBoxW * kBoxH * kBoxD * 4;
  unsigned char *a = malloc(size), *b = malloc(size);
  GLuint rg_atlas = storage(GL_TEXTURE_3D, 1, &kRG8, kAtlasW, kAtlasH, kAtlasD), rg = box_texture(&kRG8);
  fill(a, size / 2);
  upload_box(rg, a, &kRG8);
  take_error();
  fill(b, size);
  upload_box(rg, b, &kRGBA8);
  GLenum refused = take_error();
  copy_box(rg, rg_atlas);
  check(refused == GL_INVALID_OPERATION &&
            box_landed(GL_TEXTURE_3D, rg_atlas, a, &kRG8, 0, 0, 0, 0, 0, 0, kBoxW, kBoxH, kBoxD),
        "a refused rgba upload into an rg8 staging texture leaves what the copy gives alone");
  GLuint atlas = storage(GL_TEXTURE_3D, 1, &kRGBA8, kAtlasW, kAtlasH, kAtlasD), rgba = box_texture(&kRGBA8);
  fill(a, size);
  upload_box(rgba, a, &kRGBA8);
  take_error();
  fill(b, size);
  glTexSubImage3D(GL_TEXTURE_3D, 0, 0, 0, 0, kBoxW, kBoxH, kBoxD, GL_RGB, GL_UNSIGNED_BYTE, b);
  refused = take_error();
  copy_box(rgba, atlas);
  check(refused == GL_INVALID_OPERATION && whole_box(atlas, a),
        "a refused rgb upload into an rgba8 staging texture leaves what the copy gives alone");
  GLuint all[4] = {rg_atlas, rg, atlas, rgba};
  glDeleteTextures(4, all);
  free(a);
  free(b);
}

static void ext_storage(void) {
  typedef void (GL_APIENTRY* storage_2d_fn)(GLenum, GLsizei, GLenum, GLsizei, GLsizei);
  const storage_2d_fn storage_ext = (storage_2d_fn)SDL_GL_GetProcAddress("glTexStorage2DEXT");
  if (!storage_ext) {
    printf("glTexStorage2DEXT is not there, skipped\n");
    return;
  }
  GLuint ext = 0, plain = storage(GL_TEXTURE_2D, 1, &kRGBA8, 16, 16, 1);
  glGenTextures(1, &ext);
  glBindTexture(GL_TEXTURE_2D, ext);
  storage_ext(GL_TEXTURE_2D, 1, GL_RGBA8, 16, 16);
  fill_levels(GL_TEXTURE_2D, ext, 1, &kRGBA8, 16, 16, 1);
  take_error();
  glCopyImageSubData(ext, GL_TEXTURE_2D, 0, 0, 0, 0, plain, GL_TEXTURE_2D, 0, 0, 0, 0, 16, 16, 1);
  check(take_error() == GL_NO_ERROR && same_level(GL_TEXTURE_2D, ext, 0, GL_TEXTURE_2D, plain, 0, 16, 16, 1, &kRGBA8),
        "a glTexStorage2DEXT texture copies");
  glBindTexture(GL_TEXTURE_2D, ext);
  glTexStorage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 16, 16);
  const GLenum refused = take_error();
  glCopyImageSubData(ext, GL_TEXTURE_2D, 0, 0, 0, 0, plain, GL_TEXTURE_2D, 0, 0, 0, 0, 16, 16, 1);
  check(refused == GL_INVALID_VALUE && take_error() == GL_NO_ERROR, "a refused glTexStorage2D without levels changes nothing");
  GLuint all[2] = {ext, plain};
  glDeleteTextures(2, all);
}

static void copied_into_staging(void) {
  const size_t size = (size_t)kBoxW * kBoxH * kBoxD * 4;
  unsigned char *a = malloc(size), *b = malloc(size);
  GLuint atlas = storage(GL_TEXTURE_3D, 1, &kRGBA8, kAtlasW, kAtlasH, kAtlasD), staging = box_texture(&kRGBA8),
         other = box_texture(&kRGBA8);
  fill(a, size);
  upload_box(staging, a, &kRGBA8);
  fill(b, size);
  upload_box(other, b, &kRGBA8);
  copy_box(other, staging);
  copy_box(staging, atlas);
  check(whole_box(atlas, b), "a copy into a staging texture replaces what a copy out of it gives");
  GLuint all[3] = {atlas, staging, other};
  glDeleteTextures(3, all);
  free(a);
  free(b);
}

static void untracked_storage(void) {
  typedef void (GL_APIENTRY* texture_storage_2d_fn)(GLuint, GLenum, GLsizei, GLenum, GLsizei, GLsizei);
  const texture_storage_2d_fn storage_dsa = (texture_storage_2d_fn)SDL_GL_GetProcAddress("glTextureStorage2DEXT");
  if (!storage_dsa) {
    printf("glTextureStorage2DEXT is not there, skipped\n");
    return;
  }
  GLuint loose = 0, plain = storage(GL_TEXTURE_2D, 1, &kRGBA8, 16, 16, 1);
  glGenTextures(1, &loose);
  glBindTexture(GL_TEXTURE_2D, loose);
  storage_dsa(loose, GL_TEXTURE_2D, 1, GL_RGBA8, 16, 16);
  take_error();
  glTexStorage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 16, 16);
  const GLenum refused = take_error();
  glCopyImageSubData(loose, GL_TEXTURE_2D, 0, 0, 0, 0, plain, GL_TEXTURE_2D, 0, 0, 0, 0, 16, 16, 1);
  const GLenum copied = take_error();
  check(refused == GL_INVALID_VALUE && (copied == GL_NO_ERROR || copied == GL_INVALID_OPERATION),
        "a refused glTexStorage2D without levels on a texture the bridge never saw leaves copies alone");
  GLuint all[2] = {loose, plain};
  glDeleteTextures(2, all);
}

static void etc_stream(GLenum format, int block_bytes, GLsizei w, GLsizei h, GLsizei bigger_w, GLsizei bigger_h,
                       const char* what) {
  int levels = 1;
  while (half(w, levels - 1) > 1 || half(h, levels - 1) > 1) levels++;
  GLuint src = 0, dst = 0;
  glGenTextures(1, &src);
  glBindTexture(GL_TEXTURE_2D, src);
  glTexStorage2D(GL_TEXTURE_2D, levels, format, w, h);
  for (int level = 0; level < levels; level++) {
    const GLsizei lw = half(w, level), lh = half(h, level);
    const int size = ((lw + 3) / 4) * ((lh + 3) / 4) * block_bytes;
    unsigned char* blocks = malloc((size_t)size);
    fill(blocks, (size_t)size);
    glCompressedTexSubImage2D(GL_TEXTURE_2D, level, 0, 0, lw, lh, format, size, blocks);
    free(blocks);
  }
  glGenTextures(1, &dst);
  glBindTexture(GL_TEXTURE_2D, dst);
  glTexStorage2D(GL_TEXTURE_2D, levels + 1, format, bigger_w, bigger_h);
  for (int level = 0; level < levels; level++)
    glCopyImageSubData(src, GL_TEXTURE_2D, level, 0, 0, 0, dst, GL_TEXTURE_2D, level + 1, 0, 0, 0, half(w, level),
                       half(h, level), 1);
  int same = take_error() == GL_NO_ERROR;
  for (int level = 0; level < levels && same; level++)
    same = same_level(GL_TEXTURE_2D, src, level, GL_TEXTURE_2D, dst, level + 1, half(w, level), half(h, level), 1, &kRGBA8);
  check(same, what);
  glDeleteTextures(1, &src);
  glDeleteTextures(1, &dst);
}

static void reduce(GLenum target, const struct format* f, GLsizei w, GLsizei h, GLsizei d, int faces_one_by_one,
                   const char* what) {
  int levels = 1;
  while (half(w, levels - 1) > 1 || half(h, levels - 1) > 1 || (target == GL_TEXTURE_3D && half(d, levels - 1) > 1))
    levels++;
  const GLsizei dd = target == GL_TEXTURE_3D ? half(d, 1) : d;
  GLuint src = storage(target, levels, f, w, h, d), dst = storage(target, levels - 1, f, half(w, 1), half(h, 1), dd);
  fill_levels(target, src, levels, f, w, h, d);
  for (int level = 0; level + 1 < levels; level++) {
    const GLsizei lw = half(w, level + 1), lh = half(h, level + 1);
    const GLsizei ld = target == GL_TEXTURE_3D ? half(d, level + 1) : target == GL_TEXTURE_CUBE_MAP ? 6 : d;
    if (faces_one_by_one)
      for (int face = 0; face < 6; face++)
        glCopyImageSubData(src, GL_TEXTURE_CUBE_MAP_POSITIVE_X + (GLenum)face, level + 1, 0, 0, 0, dst,
                           GL_TEXTURE_CUBE_MAP_POSITIVE_X + (GLenum)face, level, 0, 0, 0, lw, lh, 1);
    else
      glCopyImageSubData(src, target, level + 1, 0, 0, 0, dst, target, level, 0, 0, 0, lw, lh, ld);
  }
  int same = take_error() == GL_NO_ERROR;
  for (int level = 0; level + 1 < levels && same; level++) {
    const GLsizei ld = target == GL_TEXTURE_3D ? half(d, level + 1) : target == GL_TEXTURE_CUBE_MAP ? 6 : d;
    same = same_level(target, src, level + 1, target, dst, level, half(w, level + 1), half(h, level + 1), ld, f);
  }
  check(same, what);
  glDeleteTextures(1, &src);
  glDeleteTextures(1, &dst);
}

static void renderbuffers(void) {
  GLuint rb[2] = {0, 0}, framebuffer = 0;
  glGenRenderbuffers(2, rb);
  glGenFramebuffers(1, &framebuffer);
  glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
  for (int i = 0; i < 2; i++) {
    glBindRenderbuffer(GL_RENDERBUFFER, rb[i]);
    glRenderbufferStorage(GL_RENDERBUFFER, GL_RGBA8, 32, 32);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, rb[i]);
    glClearColor(i ? 0.0f : 0.2f, 0.4f, i ? 1.0f : 0.6f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);
  }
  glBindFramebuffer(GL_FRAMEBUFFER, 0);
  glDeleteFramebuffers(1, &framebuffer);
  GLuint texture = storage(GL_TEXTURE_2D, 1, &kRGBA8, 32, 32, 1);
  fill_levels(GL_TEXTURE_2D, texture, 1, &kRGBA8, 32, 32, 1);
  glCopyImageSubData(rb[0], GL_RENDERBUFFER, 0, 4, 4, 0, texture, GL_TEXTURE_2D, 0, 8, 8, 0, 16, 16, 1);
  glCopyImageSubData(texture, GL_TEXTURE_2D, 0, 0, 0, 0, rb[1], GL_RENDERBUFFER, 0, 0, 0, 0, 32, 16, 1);
  int same = take_error() == GL_NO_ERROR;
  unsigned char* a = read_image(GL_RENDERBUFFER, rb[0], 0, 0, 32, 32, &kRGBA8);
  unsigned char* b = read_image(GL_TEXTURE_2D, texture, 0, 0, 32, 32, &kRGBA8);
  unsigned char* c = read_image(GL_RENDERBUFFER, rb[1], 0, 0, 32, 32, &kRGBA8);
  same = same && same_region(a, 32, 4, 4, b, 32, 8, 8, 16, 16, 4) && same_region(b, 32, 0, 0, c, 32, 0, 0, 32, 16, 4) &&
         c[(20 * 32 + 3) * 4 + 2] == 255;
  check(same, "renderbuffer to texture and texture to renderbuffer copies");
  free(a);
  free(b);
  free(c);
  glDeleteTextures(1, &texture);
  glDeleteRenderbuffers(2, rb);
}

static void same_texture(void) {
  GLuint texture = storage(GL_TEXTURE_2D, 2, &kRGBA8, 64, 64, 1);
  fill_levels(GL_TEXTURE_2D, texture, 2, &kRGBA8, 64, 64, 1);
  unsigned char* before = read_image(GL_TEXTURE_2D, texture, 0, 0, 64, 64, &kRGBA8);
  glCopyImageSubData(texture, GL_TEXTURE_2D, 0, 0, 0, 0, texture, GL_TEXTURE_2D, 0, 32, 32, 0, 16, 16, 1);
  glCopyImageSubData(texture, GL_TEXTURE_2D, 0, 8, 8, 0, texture, GL_TEXTURE_2D, 1, 0, 0, 0, 32, 32, 1);
  int same = take_error() == GL_NO_ERROR;
  unsigned char* after = read_image(GL_TEXTURE_2D, texture, 0, 0, 64, 64, &kRGBA8);
  unsigned char* small = read_image(GL_TEXTURE_2D, texture, 1, 0, 32, 32, &kRGBA8);
  same = same && same_region(before, 64, 0, 0, after, 64, 32, 32, 16, 16, 4) &&
         same_region(before, 64, 0, 0, after, 64, 0, 0, 64, 32, 4) && same_region(after, 64, 8, 8, small, 32, 0, 0, 32, 32, 4);
  check(same, "copies inside one texture, to the same level and to another level");
  free(before);
  free(after);
  free(small);
  glDeleteTextures(1, &texture);
}

static void mutable_textures(void) {
  GLuint src = 0, dst = 0;
  unsigned char* pixels = malloc(64 * 64 * 4);
  fill(pixels, 64 * 64 * 4);
  glGenTextures(1, &src);
  glBindTexture(GL_TEXTURE_2D, src);
  glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 64, 64, 0, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
  glGenerateMipmap(GL_TEXTURE_2D);
  glGenTextures(1, &dst);
  glBindTexture(GL_TEXTURE_2D, dst);
  glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 16, 16, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
  glCopyImageSubData(src, GL_TEXTURE_2D, 2, 0, 0, 0, dst, GL_TEXTURE_2D, 0, 0, 0, 0, 16, 16, 1);
  const int same = take_error() == GL_NO_ERROR && same_level(GL_TEXTURE_2D, src, 2, GL_TEXTURE_2D, dst, 0, 16, 16, 1, &kRGBA8);
  check(same, "a mipmapped glTexImage2D texture copies into a sized one");
  free(pixels);
  glDeleteTextures(1, &src);
  glDeleteTextures(1, &dst);
}

static void keeps_state(void) {
  GLuint textures[4] = {0, 0, 0, 0}, framebuffers[2] = {0, 0}, rb = 0, app[2] = {0, 0};
  const GLenum targets[4] = {GL_TEXTURE_2D, GL_TEXTURE_3D, GL_TEXTURE_2D_ARRAY, GL_TEXTURE_CUBE_MAP};
  const GLenum bindings[4] = {GL_TEXTURE_BINDING_2D, GL_TEXTURE_BINDING_3D, GL_TEXTURE_BINDING_2D_ARRAY,
                              GL_TEXTURE_BINDING_CUBE_MAP};
  GLuint a2 = storage(GL_TEXTURE_2D, 1, &kRGBA8, 16, 16, 1), b2 = storage(GL_TEXTURE_2D, 1, &kRGBA8, 16, 16, 1);
  GLuint a3 = storage(GL_TEXTURE_3D, 1, &kRGBA8, 8, 8, 4), b3 = storage(GL_TEXTURE_3D, 1, &kRGBA8, 8, 8, 4);
  GLuint af = storage(GL_TEXTURE_2D, 1, &kRGBA16F, 8, 8, 1), bf = storage(GL_TEXTURE_2D, 1, &kRGBA16F, 8, 8, 1);
  glGenRenderbuffers(1, &rb);
  glBindRenderbuffer(GL_RENDERBUFFER, rb);
  glRenderbufferStorage(GL_RENDERBUFFER, GL_RGBA8, 16, 16);
  glGenTextures(4, textures);
  glGenFramebuffers(2, framebuffers);
  glGenTextures(2, app);
  glBindTexture(GL_TEXTURE_2D, app[0]);
  glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, 4, 4);
  glBindTexture(GL_TEXTURE_2D, app[1]);
  glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, 4, 4);
  for (int i = 0; i < 2; i++) {
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffers[i]);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, app[i], 0);
  }
  glActiveTexture(GL_TEXTURE5);
  for (int i = 0; i < 4; i++) glBindTexture(targets[i], textures[i]);
  glBindFramebuffer(GL_READ_FRAMEBUFFER, framebuffers[0]);
  glBindFramebuffer(GL_DRAW_FRAMEBUFFER, framebuffers[1]);
  glBindRenderbuffer(GL_RENDERBUFFER, 0);
  glEnable(GL_SCISSOR_TEST);
  glScissor(1, 1, 1, 1);
  take_error();
  glCopyImageSubData(a2, GL_TEXTURE_2D, 0, 0, 0, 0, b2, GL_TEXTURE_2D, 0, 0, 0, 0, 16, 16, 1);
  glCopyImageSubData(a3, GL_TEXTURE_3D, 0, 0, 0, 0, b3, GL_TEXTURE_3D, 0, 0, 0, 0, 8, 8, 4);
  glCopyImageSubData(af, GL_TEXTURE_2D, 0, 0, 0, 0, bf, GL_TEXTURE_2D, 0, 0, 0, 0, 8, 8, 1);
  glCopyImageSubData(a2, GL_TEXTURE_2D, 0, 0, 0, 0, rb, GL_RENDERBUFFER, 0, 0, 0, 0, 16, 16, 1);
  glCopyImageSubData(a2, GL_TEXTURE_2D, 0, 0, 0, 0, a2, GL_TEXTURE_2D, 0, 8, 8, 0, 8, 8, 1);
  int kept = take_error() == GL_NO_ERROR;
  GLint value = 0;
  glGetIntegerv(GL_ACTIVE_TEXTURE, &value);
  kept = kept && value == GL_TEXTURE5;
  for (int i = 0; i < 4; i++) {
    glGetIntegerv(bindings[i], &value);
    kept = kept && (GLuint)value == textures[i];
  }
  glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &value);
  kept = kept && (GLuint)value == framebuffers[0];
  glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &value);
  kept = kept && (GLuint)value == framebuffers[1];
  glGetIntegerv(GL_RENDERBUFFER_BINDING, &value);
  kept = kept && value == 0 && glIsEnabled(GL_SCISSOR_TEST);
  check(kept, "texture, framebuffer and renderbuffer bindings, the active unit and the scissor test stay as they were");
  glDisable(GL_SCISSOR_TEST);
  glActiveTexture(GL_TEXTURE0);
  glBindFramebuffer(GL_FRAMEBUFFER, 0);
  glDeleteFramebuffers(2, framebuffers);
  glDeleteTextures(4, textures);
  glDeleteTextures(2, app);
  glDeleteRenderbuffers(1, &rb);
  GLuint all[6] = {a2, b2, a3, b3, af, bf};
  glDeleteTextures(6, all);
}

static void errors(void) {
  GLuint a = storage(GL_TEXTURE_2D, 2, &kRGBA8, 16, 16, 1), b = storage(GL_TEXTURE_2D, 2, &kRGBA8, 16, 16, 1);
  GLuint rg = storage(GL_TEXTURE_2D, 1, &kRG8, 16, 16, 1), etc = 0, loose = 0;
  fill_levels(GL_TEXTURE_2D, a, 2, &kRGBA8, 16, 16, 1);
  fill_levels(GL_TEXTURE_2D, b, 2, &kRGBA8, 16, 16, 1);
  glGenTextures(1, &etc);
  glBindTexture(GL_TEXTURE_2D, etc);
  glTexStorage2D(GL_TEXTURE_2D, 1, GL_COMPRESSED_RGB8_ETC2, 16, 16);
  glGenTextures(1, &loose);
  glBindTexture(GL_TEXTURE_2D, loose);
  glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 16, 16, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
  unsigned char* before = read_image(GL_TEXTURE_2D, b, 0, 0, 16, 16, &kRGBA8);
  take_error();
  glCopyImageSubData(0x7777, GL_TEXTURE_2D, 0, 0, 0, 0, b, GL_TEXTURE_2D, 0, 0, 0, 0, 4, 4, 1);
  check(take_error() == GL_INVALID_VALUE, "a name that is no texture is GL_INVALID_VALUE");
  glCopyImageSubData(a, GL_TEXTURE_3D, 0, 0, 0, 0, b, GL_TEXTURE_2D, 0, 0, 0, 0, 4, 4, 1);
  check(take_error() == GL_INVALID_ENUM, "the wrong target for a texture is GL_INVALID_ENUM");
  glCopyImageSubData(a, 0x1234, 0, 0, 0, 0, b, GL_TEXTURE_2D, 0, 0, 0, 0, 4, 4, 1);
  check(take_error() == GL_INVALID_ENUM, "a target that is no target is GL_INVALID_ENUM");
  glCopyImageSubData(a, GL_TEXTURE_2D, 2, 0, 0, 0, b, GL_TEXTURE_2D, 0, 0, 0, 0, 4, 4, 1);
  check(take_error() == GL_INVALID_VALUE, "a level the texture doesn't have is GL_INVALID_VALUE");
  glCopyImageSubData(a, GL_TEXTURE_2D, 0, 8, 8, 0, b, GL_TEXTURE_2D, 0, 0, 0, 0, 9, 8, 1);
  check(take_error() == GL_INVALID_VALUE, "a region past the edge is GL_INVALID_VALUE");
  glCopyImageSubData(a, GL_TEXTURE_2D, 0, 0, 0, 0, b, GL_TEXTURE_2D, 0, 0, 0, 0, -1, 4, 1);
  check(take_error() == GL_INVALID_VALUE, "a negative width is GL_INVALID_VALUE");
  glCopyImageSubData(a, GL_TEXTURE_2D, 0, 0, 0, 0, rg, GL_TEXTURE_2D, 0, 0, 0, 0, 4, 4, 1);
  check(take_error() == GL_INVALID_OPERATION, "rgba8 to rg8 is GL_INVALID_OPERATION");
  glCopyImageSubData(a, GL_TEXTURE_2D, 0, 0, 0, 0, loose, GL_TEXTURE_2D, 0, 0, 0, 0, 4, 4, 1);
  check(take_error() == GL_INVALID_OPERATION, "a texture that is not complete is GL_INVALID_OPERATION");
  if (!es32) {
    glCopyImageSubData(etc, GL_TEXTURE_2D, 0, 2, 0, 0, etc, GL_TEXTURE_2D, 0, 8, 8, 0, 4, 4, 1);
    check(take_error() == GL_INVALID_VALUE, "an etc2 region off the 4x4 blocks is GL_INVALID_VALUE");
  }
  glCopyImageSubData(a, GL_TEXTURE_2D, 0, 0, 0, 0, b, GL_TEXTURE_2D, 0, 0, 0, 0, 0, 4, 1);
  check(take_error() == GL_NO_ERROR, "an empty region is no error");
  unsigned char* after = read_image(GL_TEXTURE_2D, b, 0, 0, 16, 16, &kRGBA8);
  check(memcmp(before, after, 16 * 16 * 4) == 0, "the refused copies left the destination alone");
  free(before);
  free(after);
  GLuint all[5] = {a, b, rg, etc, loose};
  glDeleteTextures(5, all);
}

int main(void) {
  if (!SDL_Init(SDL_INIT_VIDEO)) {
    printf("SDL_Init failed: %s\n", SDL_GetError());
    return 2;
  }
  SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_ES);
  SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 3);
  SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 0);
  SDL_Window* window = SDL_CreateWindow("glcopy_test", 64, 64, SDL_WINDOW_OPENGL | SDL_WINDOW_HIDDEN);
  if (!window) {
    printf("SDL_CreateWindow failed: %s\n", SDL_GetError());
    return 2;
  }
  SDL_GLContext context = SDL_GL_CreateContext(window);
  if (!context) {
    printf("no OpenGL ES 3.0 context: %s\n", SDL_GetError());
    return 2;
  }
  SDL_GL_MakeCurrent(window, context);
  const char* version = (const char*)glGetString(GL_VERSION);
  es32 = version && strncmp(version, "OpenGL ES 3.", 12) == 0 && version[12] >= '2';
  printf("%s | %s\n", version, (const char*)glGetString(GL_RENDERER));
  advertising();
  light_grid(&kRGBA8, "rgba8 light grid blocks land where they belong in the 3D atlas");
  light_grid(&kRG8, "rg8 light grid blocks land where they belong in the 3D atlas");
  staging_uploads();
  discard_copies();
  attached_before_storage(0, "a texture attached before its storage is never taken as an upload");
  attached_before_storage(600, "a texture attached before its storage stays known when the tracking table grows");
  refused_uploads();
  ext_storage();
  untracked_storage();
  copied_into_staging();
  etc_stream(GL_COMPRESSED_RGB8_ETC2, 8, 42, 20, 85, 41, "etc2 rgb mips 42x20 copy one level down into 85x41");
  etc_stream(GL_COMPRESSED_RGBA8_ETC2_EAC, 16, 64, 64, 128, 128, "etc2 rgba mips 64x64 copy one level down into 128x128");
  etc_stream(GL_ETC1_RGB8_OES, 8, 30, 62, 60, 124, "etc1 mips 30x62 copy one level down into 60x124");
  reduce(GL_TEXTURE_2D, &kRGBA8, 64, 64, 1, 0, "rgba8 2D mips copy one level up into a smaller texture");
  reduce(GL_TEXTURE_CUBE_MAP, &kRGB10A2, 32, 32, 1, 1, "rgb10_a2 cube faces given as face targets copy one level up");
  reduce(GL_TEXTURE_CUBE_MAP, &kRGBA8, 32, 32, 1, 0, "rgba8 cube maps copy all six faces at once");
  reduce(GL_TEXTURE_2D_ARRAY, &kRGBA8, 16, 16, 4, 0, "rgba8 2D arrays copy every layer");
  reduce(GL_TEXTURE_3D, &kRGBA8, 32, 32, 16, 0, "rgba8 3D textures copy with the depth halving");
  reduce(GL_TEXTURE_2D, &kRGBA8UI, 16, 16, 1, 0, "rgba8ui integer textures copy");
  reduce(GL_TEXTURE_2D, &kRGBA16F, 16, 16, 1, 0, "rgba16f float textures copy");
  reduce(GL_TEXTURE_2D, &kSRGB8A8, 16, 16, 1, 0, "srgb8_alpha8 textures copy without conversion");
  renderbuffers();
  same_texture();
  mutable_textures();
  keeps_state();
  errors();
  SDL_GL_DestroyContext(context);
  SDL_DestroyWindow(window);
  SDL_Quit();
  printf("%s\n", failures ? "FAILED" : "all passed");
  return failures ? 1 : 0;
}
