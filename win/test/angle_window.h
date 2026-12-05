#include <SDL3/SDL.h>
#include <stdio.h>

enum {
  kAngleNone = 0x3038,
  kAnglePlatform = 0x3202,
  kAnglePlatformType = 0x3203,
  kAngleTypeD3D11 = 0x3208,
  kAngleDeviceType = 0x3209,
  kAngleDeviceHardware = 0x320A,
  kAnglePresentPath = 0x33A4,
  kAnglePresentFast = 0x33A9,
  kAngleFeaturesEnabled = 0x3466,
};

static const char* g_angle_features[] = {"allowES3OnFL10_0", NULL};

static SDL_EGLAttrib* SDLCALL angle_platform_attributes(void* unused) {
  (void)unused;
  SDL_EGLAttrib* a = (SDL_EGLAttrib*)SDL_malloc(sizeof(SDL_EGLAttrib) * 9);
  if (!a) return NULL;
  a[0] = kAnglePresentPath;
  a[1] = kAnglePresentFast;
  a[2] = kAnglePlatformType;
  a[3] = kAngleTypeD3D11;
  a[4] = kAngleDeviceType;
  a[5] = kAngleDeviceHardware;
  a[6] = kAngleFeaturesEnabled;
  a[7] = (SDL_EGLAttrib)g_angle_features;
  a[8] = kAngleNone;
  return a;
}

static void angle_before_init(const char* bin) {
  char path[1024];
  SDL_SetHint(SDL_HINT_VIDEO_FORCE_EGL, "1");
  SDL_SetHint(SDL_HINT_OPENGL_ES_DRIVER, "1");
  snprintf(path, sizeof path, "%s\\libGLESv2.dll", bin);
  SDL_SetHint(SDL_HINT_OPENGL_LIBRARY, path);
  snprintf(path, sizeof path, "%s\\libEGL.dll", bin);
  SDL_SetHint(SDL_HINT_EGL_LIBRARY, path);
  snprintf(path, sizeof path, "%s\\d3dcompiler_47.dll", bin);
  SDL_SetHint(SDL_HINT_VIDEO_WIN_D3DCOMPILER, path);
}

static void angle_after_init(void) {
  SDL_GL_SetAttribute(SDL_GL_EGL_PLATFORM, kAnglePlatform);
  SDL_EGL_SetAttributeCallbacks(angle_platform_attributes, NULL, NULL, NULL);
}
