#define GL_GLEXT_PROTOTYPES 1
#include <GLES3/gl32.h>
#include <GLES2/gl2ext.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "angle_window.h"

enum { kWidth = 960, kHeight = 540, kTiles = 32 };

static const double kEast = -996.97, kSouth = 2821.5, kNear = 0.1, kFar = 100000.0;
static const float kTile = 128.0f, kSnow = 0.01f;

static const char kVertex[] =
    "#version 300 es\n"
    "uniform vec4 CB0[4];\n"
    "uniform float HEIGHT;\n"
    "layout(location = 0) in vec4 POSITION;\n"
    "out vec2 VARYING1;\n"
    "void main()\n"
    "{\n"
    "    gl_Position = vec4(POSITION.x, HEIGHT, POSITION.z, 1.0) * mat4(CB0[0], CB0[1], CB0[2], CB0[3]);\n"
    "    VARYING1 = vec2(0.0);\n"
    "}\n";
static const char kColor[] =
    "#version 300 es\n"
    "precision highp float;\n"
    "uniform float LAYER;\n"
    "in vec2 VARYING1;\n"
    "out vec4 color;\n"
    "void main()\n"
    "{\n"
    "    color = vec4(LAYER, 0.0, 0.0, 1.0);\n"
    "}\n";
static const char kFlat[] =
    "#version 300 es\n"
    "uniform float DEPTH;\n"
    "uniform float SIDE;\n"
    "layout(location = 0) in vec4 POSITION;\n"
    "out vec2 VARYING1;\n"
    "void main()\n"
    "{\n"
    "    gl_Position = vec4(POSITION.xy, DEPTH + SIDE, 1.0);\n"
    "    VARYING1 = vec2(DEPTH, 1.0);\n"
    "}\n";
static const char kShadow[] =
    "#version 300 es\n"
    "precision highp float;\n"
    "in vec2 VARYING1;\n"
    "out vec4 color;\n"
    "void main()\n"
    "{\n"
    "    gl_FragDepth = (clamp(VARYING1.x, 0.0, 1.0) * 0.5) + 0.5;\n"
    "    color = vec4(0.0, 0.0, 0.0, 1.0);\n"
    "}\n";
static const char kClouds[] =
    "#version 300 es\n"
    "precision highp float;\n"
    "in vec2 VARYING1;\n"
    "out vec4 color;\n"
    "void main()\n"
    "{\n"
    "    gl_FragDepth = 0.50000011920928955078125;\n"
    "    color = vec4(0.0, 0.0, 0.0, 1.0);\n"
    "}\n";
static const char kMark[] =
    "#version 300 es\n"
    "precision highp float;\n"
    "in vec2 VARYING1;\n"
    "out vec4 color;\n"
    "void main()\n"
    "{\n"
    "    color = vec4(1.0);\n"
    "}\n";

static int failures;

static void check(int ok, const char* what) {
  printf("%s: %s\n", ok ? "ok" : "FAILED", what);
  if (!ok) failures++;
}

static GLuint program(const char* vertex, const char* fragment) {
  const GLuint p = glCreateProgram();
  const char* const sources[2] = {vertex, fragment};
  for (int i = 0; i < 2; i++) {
    const GLuint s = glCreateShader(i ? GL_FRAGMENT_SHADER : GL_VERTEX_SHADER);
    glShaderSource(s, 1, &sources[i], NULL);
    glCompileShader(s);
    glAttachShader(p, s);
    glDeleteShader(s);
  }
  glLinkProgram(p);
  GLint linked = 0;
  glGetProgramiv(p, GL_LINK_STATUS, &linked);
  if (!linked) {
    char log[2048] = "";
    glGetProgramInfoLog(p, sizeof log, NULL, log);
    printf("FAILED: a program doesn't link: %s\n", log);
    exit(1);
  }
  return p;
}

static void draw_layer(GLuint p, float height, float layer) {
  glUniform1f(glGetUniformLocation(p, "HEIGHT"), height);
  glUniform1f(glGetUniformLocation(p, "LAYER"), layer);
  glDrawArrays(GL_TRIANGLES, 0, kTiles * kTiles * 6);
}

static void look(GLuint p, double height, double pitch) {
  const double c[3] = {kEast, height, kSouth};
  const double yaw = 2.39, forward[3] = {sin(yaw) * cos(pitch), -sin(pitch), cos(yaw) * cos(pitch)};
  const double right[3] = {-cos(yaw), 0, sin(yaw)};
  const double up[3] = {sin(yaw) * sin(pitch), cos(pitch), cos(yaw) * sin(pitch)};
  double rows[4][4];
  for (int i = 0; i < 3; i++) {
    rows[0][i] = 0.8 * right[i];
    rows[1][i] = 1.43 * up[i];
    rows[2][i] = -kNear / (kFar - kNear) * forward[i];
    rows[3][i] = forward[i];
  }
  float view[16];
  for (int k = 0; k < 4; k++) {
    rows[k][3] = -(rows[k][0] * c[0] + rows[k][1] * c[1] + rows[k][2] * c[2]) + (k == 2 ? kNear * kFar / (kFar - kNear) : 0);
    for (int i = 0; i < 4; i++) view[k * 4 + i] = (float)rows[k][i];
  }
  glUniform4fv(glGetUniformLocation(p, "CB0"), 4, view);
}

static void layers(GLuint tiles, int wanted) {
  static const double heights[] = {60, 120, 250, 500}, pitches[] = {1.5, 0.8, 0.35};
  static const char* const views[] = {"straight down", "45 degrees", "20 degrees"};
  const GLuint p = program(kVertex, kColor);
  unsigned char* pixels = malloc(kWidth * kHeight * 4);
  int filled = 1;
  long wrong = 0, all = 0;
  glUseProgram(p);
  glBindBuffer(GL_ARRAY_BUFFER, tiles);
  glVertexAttribPointer(0, 4, GL_FLOAT, GL_FALSE, 0, NULL);
  for (int q = 0; q < 3; q++) {
    for (int h = 0; h < 4; h++) {
      int seen = 0, ground = 0;
      look(p, heights[h], pitches[q]);
      glClearBufferfv(GL_COLOR, 0, (const float[4]){0, 0, 0, 0});
      glClearBufferfv(GL_DEPTH, 0, (const float[1]){0});
      draw_layer(p, kSnow, 1.0f);
      draw_layer(p, 0.0f, 0.0f);
      glReadPixels(0, 0, kWidth, kHeight, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
      for (int i = 0; i < kWidth * kHeight; i++) {
        seen += pixels[i * 4 + 3] == 255;
        ground += pixels[i * 4 + 3] == 255 && pixels[i * 4] == 0;
      }
      printf("    %-13s from %3.0f studs: the ground shows through %6d of %6d pixels\n", views[q], heights[h], ground, seen);
      filled &= seen > kWidth * kHeight / 2;
      wrong += ground;
      all += seen;
    }
  }
  free(pixels);
  check(filled, "the ground fills most of every picture");
  if (wanted) check(wrong == 0, "snow 0.01 studs above the ground is always on top");
  else check(wrong > all / 20, "with depth from -1 to 1 the ground shows through, so the pictures above mean something");
  glDeleteProgram(p);
}

static int wins(GLuint first, GLuint second, float depth, float side) {
  const GLuint order[2] = {first, second};
  glClearBufferfv(GL_COLOR, 0, (const float[4]){0, 0, 0, 0});
  glClearBufferfv(GL_DEPTH, 0, (const float[1]){0});
  for (int i = 0; i < 2; i++) {
    glUseProgram(order[i]);
    glUniform1f(glGetUniformLocation(order[i], "DEPTH"), depth);
    glUniform1f(glGetUniformLocation(order[i], "SIDE"), i ? side : 0.0f);
    glDrawArrays(GL_TRIANGLES, 0, 3);
  }
  unsigned char pixel[4] = {0};
  glReadPixels(kWidth / 2, kHeight / 2, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, pixel);
  return pixel[0] == 255;
}

static void written_depth(void) {
  static const float corner[] = {-1, -1, 0, 1, 3, -1, 0, 1, -1, 3, 0, 1};
  GLuint buffer = 0;
  glGenBuffers(1, &buffer);
  glBindBuffer(GL_ARRAY_BUFFER, buffer);
  glBufferData(GL_ARRAY_BUFFER, sizeof corner, corner, GL_STATIC_DRAW);
  glVertexAttribPointer(0, 4, GL_FLOAT, GL_FALSE, 0, NULL);
  const GLuint shadow = program(kFlat, kShadow), clouds = program(kFlat, kClouds), mark = program(kFlat, kMark);
  int nearer = 1, farther = 0;
  for (float depth = 0.001f; depth < 1.0f; depth *= 1.7f) {
    nearer &= wins(shadow, mark, depth, 1e-5f);
    farther |= wins(shadow, mark, depth, -1e-5f);
  }
  check(nearer, "something just in front of a shadow caster that writes its depth is drawn");
  check(!farther, "something just behind it is not");
  check(wins(clouds, mark, 0.0f, 1e-5f), "everything closer than 10000 studs is in front of the clouds");
  check(!wins(clouds, mark, 0.0f, 0.0f), "the far plane is behind them");
  glDeleteProgram(shadow);
  glDeleteProgram(clouds);
  glDeleteProgram(mark);
  glDeleteBuffers(1, &buffer);
}

int main(int argc, char** argv) {
  const char* bin = argc > 1 ? argv[1] : NULL;
  const char* choice = getenv("BLOX7_GL_UNIT_DEPTH");
  const int off = choice && strcmp(choice, "0") == 0;
  if (bin) angle_before_init(bin);
  if (!SDL_Init(SDL_INIT_VIDEO)) {
    printf("SDL_Init failed: %s\n", SDL_GetError());
    return 2;
  }
  SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_ES);
  SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 3);
  SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 0);
  if (bin) angle_after_init();
  SDL_Window* window = SDL_CreateWindow("gldepth_test", 64, 64, SDL_WINDOW_OPENGL | SDL_WINDOW_HIDDEN);
  SDL_GLContext context = window ? SDL_GL_CreateContext(window) : NULL;
  if (!context || !SDL_GL_MakeCurrent(window, context)) {
    printf("no OpenGL ES 3.0 context: %s\n", SDL_GetError());
    return 2;
  }
  printf("%s | %s\n", (const char*)glGetString(GL_VERSION), (const char*)glGetString(GL_RENDERER));
  const char* extensions = (const char*)glGetString(GL_EXTENSIONS);
  const int wanted = !off && extensions && strstr(extensions, "GL_EXT_clip_control") != NULL;
  GLint depth_mode = 0;
  if (wanted) glGetIntegerv(GL_CLIP_DEPTH_MODE_EXT, &depth_mode);
  if (wanted) check(depth_mode == GL_ZERO_TO_ONE_EXT, "the context has depth from 0 to 1");

  GLuint target[2] = {0, 0}, framebuffer = 0, tiles = 0;
  glGenRenderbuffers(2, target);
  glBindRenderbuffer(GL_RENDERBUFFER, target[0]);
  glRenderbufferStorage(GL_RENDERBUFFER, GL_RGBA8, kWidth, kHeight);
  glBindRenderbuffer(GL_RENDERBUFFER, target[1]);
  glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH_COMPONENT32F, kWidth, kHeight);
  glGenFramebuffers(1, &framebuffer);
  glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
  glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, target[0]);
  glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, target[1]);
  check(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE, "a 32 bit float depth buffer like Roblox's");
  glViewport(0, 0, kWidth, kHeight);
  glEnable(GL_DEPTH_TEST);
  glDepthFunc(GL_GEQUAL);

  float* corners = malloc(sizeof(float) * kTiles * kTiles * 6 * 4);
  float* v = corners;
  static const int kCorner[6][2] = {{0, 0}, {1, 0}, {1, 1}, {0, 0}, {1, 1}, {0, 1}};
  for (int z = 0; z < kTiles; z++)
    for (int x = 0; x < kTiles; x++)
      for (int i = 0; i < 6; i++) {
        *v++ = (float)kEast + (float)(x + kCorner[i][0] - kTiles / 2) * kTile;
        *v++ = 0.0f;
        *v++ = (float)kSouth + (float)(z + kCorner[i][1] - kTiles / 2) * kTile;
        *v++ = 1.0f;
      }
  glGenBuffers(1, &tiles);
  glBindBuffer(GL_ARRAY_BUFFER, tiles);
  glBufferData(GL_ARRAY_BUFFER, (GLsizeiptr)(sizeof(float) * kTiles * kTiles * 6 * 4), corners, GL_STATIC_DRAW);
  free(corners);
  glEnableVertexAttribArray(0);

  layers(tiles, wanted);
  written_depth();
  check(glGetError() == GL_NO_ERROR, "no GL error");
  SDL_GL_DestroyContext(context);
  SDL_DestroyWindow(window);
  SDL_Quit();
  printf("%s\n", failures ? "FAILED" : "all passed");
  return failures ? 1 : 0;
}
