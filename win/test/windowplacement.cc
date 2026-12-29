#include <SDL3/SDL.h>
#include <time.h>
#include <unistd.h>

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <string>

#include "in_vm.h"
#include "window/window.h"
#include "window/window_state_store.h"

namespace {

int g_failures = 0;

void Expect(bool ok, const std::string& what) {
  std::printf("%s  %s\n", ok ? "ok  " : "FAIL", what.c_str());
  if (!ok) ++g_failures;
}

SDL_Window* TestWindow() { return static_cast<SDL_Window*>(blox7::window::GetBackendWindow()); }

void Turns(int count) {
  for (int i = 0; i < count; ++i) {
    blox7::window::PumpEvents();
    usleep(5000);
  }
}

struct Outer {
  SDL_Rect client{};
  SDL_Rect frame{};
};

Outer Where() {
  Outer at;
  int top = 0, left = 0, bottom = 0, right = 0;
  SDL_GetWindowPosition(TestWindow(), &at.client.x, &at.client.y);
  SDL_GetWindowSize(TestWindow(), &at.client.w, &at.client.h);
  SDL_GetWindowBordersSize(TestWindow(), &top, &left, &bottom, &right);
  at.frame = {at.client.x - left, at.client.y - top, at.client.w + left + right, at.client.h + top + bottom};
  return at;
}

std::string Text(const SDL_Rect& r) {
  return std::to_string(r.w) + "x" + std::to_string(r.h) + " at " + std::to_string(r.x) + "," + std::to_string(r.y);
}

bool Inside(const SDL_Rect& inner, const SDL_Rect& outer) {
  return inner.x >= outer.x && inner.y >= outer.y && inner.x + inner.w <= outer.x + outer.w &&
         inner.y + inner.h <= outer.y + outer.h;
}

bool Start(const std::filesystem::path& state, int width, int height, const SDL_Rect* saved) {
  std::filesystem::remove(state);
  if (saved != nullptr) {
    blox7::window::PersistedWindowState last;
    last.x = saved->x;
    last.y = saved->y;
    last.width = saved->w;
    last.height = saved->h;
    last.has_position = true;
    last.configured_width = width;
    last.configured_height = height;
    last.has_configured_size = true;
    if (!blox7::window::StoreWindowState(state, last).ok()) return false;
  }
  return blox7::window::ConfigureWindowStatePersistence(state).ok() &&
         blox7::window::Init(width, height, "window placement test");
}

}  // namespace

int main(int argc, char** argv) {
  if (argc < 2) {
    std::printf("usage: windowplacement <empty directory>\n");
    return 2;
  }
  if (!in_vm()) {
    std::printf("this test shows windows, it only runs inside a VMware guest\n");
    return 3;
  }
  const std::filesystem::path state = std::filesystem::path(argv[1]) / "window-state.json";
  setenv("BLOX7_GRAPHICS_BACKEND", "direct3d9", 1);
  if (!Start(state, 640, 400, nullptr)) {
    std::printf("FAIL  a small window opens: %s\n", SDL_GetError());
    return 1;
  }
  SDL_Rect screen{}, usable{};
  SDL_GetDisplayBounds(SDL_GetDisplayForWindow(TestWindow()), &screen);
  SDL_GetDisplayUsableBounds(SDL_GetDisplayForWindow(TestWindow()), &usable);
  std::printf("screen %s, usable %s\n", Text(screen).c_str(), Text(usable).c_str());
  Outer at = Where();
  Expect(at.client.w == 640 && at.client.h == 400 && Inside(at.frame, usable), "640x400 keeps its size: " + Text(at.client));
  blox7::window::Shutdown();

  Expect(Start(state, screen.w, screen.h, nullptr), "a window as large as the screen opens");
  at = Where();
  Expect(Inside(at.frame, usable), "its frame is on the screen: client " + Text(at.client) + ", frame " + Text(at.frame));
  SDL_ShowWindow(TestWindow());
  Turns(60);
  at = Where();
  Expect(Inside(at.frame, usable), "still there once it shows: " + Text(at.client));
  const Outer before = at;
  SDL_SetWindowFullscreen(TestWindow(), true);
  Turns(120);
  at = Where();
  Expect(at.client.w == screen.w && at.client.h == screen.h, "fullscreen covers the screen: " + Text(at.client));
  SDL_SetWindowFullscreen(TestWindow(), false);
  Turns(120);
  at = Where();
  Expect(Inside(at.frame, usable) && at.client.w == before.client.w && at.client.h == before.client.h,
         "back from fullscreen: " + Text(at.client));
  blox7::window::Shutdown();
  const blox7::window::WindowStateLoadResult kept = blox7::window::LoadWindowState(state);
  Expect(kept.found && kept.state.width == at.client.w && kept.state.height == at.client.h && kept.state.y == at.client.y &&
             kept.state.configured_width == screen.w,
         "the fitted size is the one that is saved");

  const SDL_Rect corner = {0, 0, 640, 400};
  Expect(Start(state, 640, 400, &corner), "a window saved at 0,0 opens");
  at = Where();
  Expect(at.frame.y >= usable.y && at.client.w == 640 && at.client.h == 400, "its title bar is on the screen: " + Text(at.client));
  blox7::window::Shutdown();

  const SDL_Rect fine = {usable.x + 120, usable.y + 90, 640, 400};
  Expect(Start(state, 640, 400, &fine), "a window saved at a good place opens");
  at = Where();
  Expect(at.client.x == fine.x && at.client.y == fine.y, "it opens where it was: " + Text(at.client));
  blox7::window::Shutdown();

  std::printf("%s\n", g_failures == 0 ? "ok" : "FAILED");
  return g_failures == 0 ? 0 : 1;
}
