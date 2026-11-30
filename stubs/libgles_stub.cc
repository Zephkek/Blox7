#include <cstddef>
#include <cstdint>
#include <cstring>

using GLbitfield = uint32_t;
using GLboolean = uint8_t;
using GLchar = char;
using GLenum = uint32_t;
using GLfloat = float;
using GLint = int32_t;
using GLsizei = int32_t;
using GLuint = uint32_t;
using GLsizeiptr = std::ptrdiff_t;
using GLintptr = std::ptrdiff_t;

namespace {

constexpr GLenum kGlNoError = 0;
constexpr GLenum kGlInvalidOperation = 0x0502;
constexpr GLenum kGlFramebufferUnsupported = 0x8cdd;

thread_local GLenum g_last_error = kGlNoError;

void FillObjects(GLsizei n, GLuint* objects) {
  if (objects == nullptr || n <= 0) {
    return;
  }
  g_last_error = kGlInvalidOperation;
  std::memset(objects, 0, static_cast<size_t>(n) * sizeof(*objects));
}

void CopyString(const char* source, GLsizei buf_size, GLsizei* length,
                GLchar* info_log) {
  const GLsizei source_length =
      source == nullptr ? 0 : static_cast<GLsizei>(std::strlen(source));
  if (length != nullptr) {
    *length = source_length;
  }
  if (info_log == nullptr || buf_size <= 0) {
    return;
  }
  const GLsizei copy_length =
      source_length < buf_size - 1 ? source_length : buf_size - 1;
  if (copy_length > 0) {
    std::memcpy(info_log, source, static_cast<size_t>(copy_length));
  }
  info_log[copy_length] = '\0';
}

}  // namespace

extern "C" {

const uint8_t* glGetString(GLenum) {
  g_last_error = kGlInvalidOperation;
  return nullptr;
}

GLenum glGetError() {
  GLenum error = g_last_error;
  g_last_error = kGlNoError;
  return error;
}

void glGetIntegerv(GLenum, GLint* data) {
  if (data == nullptr) {
    return;
  }
  g_last_error = kGlInvalidOperation;
  *data = 0;
}

void glGenTextures(GLsizei n, GLuint* textures) { FillObjects(n, textures); }
void glGenBuffers(GLsizei n, GLuint* buffers) { FillObjects(n, buffers); }
void glGenFramebuffers(GLsizei n, GLuint* framebuffers) {
  FillObjects(n, framebuffers);
}
void glGenRenderbuffers(GLsizei n, GLuint* renderbuffers) {
  FillObjects(n, renderbuffers);
}

GLuint glCreateShader(GLenum) {
  g_last_error = kGlInvalidOperation;
  return 0;
}
GLuint glCreateProgram() {
  g_last_error = kGlInvalidOperation;
  return 0;
}

void glGetShaderiv(GLuint, GLenum, GLint* params) {
  if (params == nullptr) {
    return;
  }
  g_last_error = kGlInvalidOperation;
  *params = 0;
}

void glGetProgramiv(GLuint, GLenum, GLint* params) {
  if (params == nullptr) {
    return;
  }
  g_last_error = kGlInvalidOperation;
  *params = 0;
}

void glGetShaderInfoLog(GLuint, GLsizei buf_size, GLsizei* length,
                        GLchar* info_log) {
  g_last_error = kGlInvalidOperation;
  CopyString("real GLES backend unavailable", buf_size, length, info_log);
}

void glGetProgramInfoLog(GLuint, GLsizei buf_size, GLsizei* length,
                         GLchar* info_log) {
  g_last_error = kGlInvalidOperation;
  CopyString("real GLES backend unavailable", buf_size, length, info_log);
}

void glGetActiveUniform(GLuint, GLuint, GLsizei buf_size,
                        GLsizei* length, GLint* size, GLenum* type,
                        GLchar* name) {
  g_last_error = kGlInvalidOperation;
  if (size != nullptr) {
    *size = 0;
  }
  if (type != nullptr) {
    *type = 0;
  }
  CopyString("", buf_size, length, name);
}

GLint glGetUniformLocation(GLuint, const GLchar*) {
  g_last_error = kGlInvalidOperation;
  return -1;
}

GLenum glCheckFramebufferStatus(GLenum) {
  g_last_error = kGlInvalidOperation;
  return kGlFramebufferUnsupported;
}

void glViewport(GLint, GLint, GLsizei, GLsizei) {
  g_last_error = kGlInvalidOperation;
}

void glActiveTexture(GLenum) { g_last_error = kGlInvalidOperation; }
void glAttachShader(GLuint, GLuint) {
  g_last_error = kGlInvalidOperation;
}
void glBindAttribLocation(GLuint, GLuint,
                          const GLchar*) {
  g_last_error = kGlInvalidOperation;
}
void glBindBuffer(GLenum, GLuint) {
  g_last_error = kGlInvalidOperation;
}
void glBindFramebuffer(GLenum, GLuint) {
  g_last_error = kGlInvalidOperation;
}
void glBindRenderbuffer(GLenum, GLuint) {
  g_last_error = kGlInvalidOperation;
}
void glBindTexture(GLenum, GLuint) {
  g_last_error = kGlInvalidOperation;
}
void glBlendFunc(GLenum, GLenum) {
  g_last_error = kGlInvalidOperation;
}
void glBlendFuncSeparate(GLenum, GLenum,
                         GLenum, GLenum) {
  g_last_error = kGlInvalidOperation;
}
void glBufferData(GLenum, GLsizeiptr, const void*,
                  GLenum) {
  g_last_error = kGlInvalidOperation;
}
void glBufferSubData(GLenum, GLintptr,
                     GLsizeiptr, const void*) {
  g_last_error = kGlInvalidOperation;
}
void glClear(GLbitfield) { g_last_error = kGlInvalidOperation; }
void glClearColor(GLfloat, GLfloat, GLfloat,
                  GLfloat) {
  g_last_error = kGlInvalidOperation;
}
void glClearDepthf(GLfloat) { g_last_error = kGlInvalidOperation; }
void glClearStencil(GLint) { g_last_error = kGlInvalidOperation; }
void glColorMask(GLboolean, GLboolean, GLboolean,
                 GLboolean) {
  g_last_error = kGlInvalidOperation;
}
void glCompileShader(GLuint) { g_last_error = kGlInvalidOperation; }
void glCompressedTexImage2D(GLenum, GLint,
                            GLenum, GLsizei,
                            GLsizei, GLint,
                            GLsizei, const void*) {
  g_last_error = kGlInvalidOperation;
}
void glCompressedTexSubImage2D(GLenum, GLint,
                               GLint, GLint,
                               GLsizei, GLsizei,
                               GLenum, GLsizei,
                               const void*) {
  g_last_error = kGlInvalidOperation;
}
void glCopyTexSubImage2D(GLenum, GLint, GLint,
                         GLint, GLint, GLint,
                         GLsizei, GLsizei) {
  g_last_error = kGlInvalidOperation;
}
void glCullFace(GLenum) { g_last_error = kGlInvalidOperation; }
void glDeleteBuffers(GLsizei, const GLuint*) {
  g_last_error = kGlInvalidOperation;
}
void glDeleteFramebuffers(GLsizei, const GLuint*) {
  g_last_error = kGlInvalidOperation;
}
void glDeleteProgram(GLuint) { g_last_error = kGlInvalidOperation; }
void glDeleteRenderbuffers(GLsizei, const GLuint*) {
  g_last_error = kGlInvalidOperation;
}
void glDeleteShader(GLuint) { g_last_error = kGlInvalidOperation; }
void glDeleteTextures(GLsizei, const GLuint*) {
  g_last_error = kGlInvalidOperation;
}
void glDepthFunc(GLenum) { g_last_error = kGlInvalidOperation; }
void glDepthMask(GLboolean) { g_last_error = kGlInvalidOperation; }
void glDisable(GLenum) { g_last_error = kGlInvalidOperation; }
void glDisableVertexAttribArray(GLuint) { g_last_error = kGlInvalidOperation; }
void glDrawArrays(GLenum, GLint, GLsizei) {
  g_last_error = kGlInvalidOperation;
}
void glDrawElements(GLenum, GLsizei, GLenum,
                    const void*) {
  g_last_error = kGlInvalidOperation;
}
void glEnable(GLenum) { g_last_error = kGlInvalidOperation; }
void glEnableVertexAttribArray(GLuint) { g_last_error = kGlInvalidOperation; }
void glFramebufferRenderbuffer(GLenum, GLenum,
                               GLenum,
                               GLuint) {
  g_last_error = kGlInvalidOperation;
}
void glFramebufferTexture2D(GLenum, GLenum,
                            GLenum, GLuint,
                            GLint) {
  g_last_error = kGlInvalidOperation;
}
void glGenerateMipmap(GLenum) { g_last_error = kGlInvalidOperation; }
void glLinkProgram(GLuint) { g_last_error = kGlInvalidOperation; }
void glPixelStorei(GLenum, GLint) {
  g_last_error = kGlInvalidOperation;
}
void glPolygonOffset(GLfloat, GLfloat) {
  g_last_error = kGlInvalidOperation;
}
void glReadPixels(GLint, GLint, GLsizei, GLsizei,
                  GLenum, GLenum, void*) {
  g_last_error = kGlInvalidOperation;
}
void glReleaseShaderCompiler() { g_last_error = kGlInvalidOperation; }
void glRenderbufferStorage(GLenum, GLenum,
                           GLsizei, GLsizei) {
  g_last_error = kGlInvalidOperation;
}
void glScissor(GLint, GLint, GLsizei,
               GLsizei) {
  g_last_error = kGlInvalidOperation;
}
void glShaderSource(GLuint, GLsizei,
                    const GLchar* const*, const GLint*) {
  g_last_error = kGlInvalidOperation;
}
void glStencilFunc(GLenum, GLint, GLuint) {
  g_last_error = kGlInvalidOperation;
}
void glStencilMask(GLuint) { g_last_error = kGlInvalidOperation; }
void glStencilOp(GLenum, GLenum, GLenum) {
  g_last_error = kGlInvalidOperation;
}
void glTexImage2D(GLenum, GLint, GLint,
                  GLsizei, GLsizei, GLint,
                  GLenum, GLenum, const void*) {
  g_last_error = kGlInvalidOperation;
}
void glTexParameterf(GLenum, GLenum, GLfloat) {
  g_last_error = kGlInvalidOperation;
}
void glTexParameterfv(GLenum, GLenum,
                      const GLfloat*) {
  g_last_error = kGlInvalidOperation;
}
void glTexParameteri(GLenum, GLenum, GLint) {
  g_last_error = kGlInvalidOperation;
}
void glTexSubImage2D(GLenum, GLint, GLint,
                     GLint, GLsizei, GLsizei,
                     GLenum, GLenum,
                     const void*) {
  g_last_error = kGlInvalidOperation;
}
void glUniform1i(GLint, GLint) {
  g_last_error = kGlInvalidOperation;
}
void glUseProgram(GLuint) { g_last_error = kGlInvalidOperation; }
void glVertexAttribPointer(GLuint, GLint, GLenum,
                           GLboolean, GLsizei,
                           const void*) {
  g_last_error = kGlInvalidOperation;
}

}  // extern "C"
