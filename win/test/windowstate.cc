#include <dirent.h>
#include <dlfcn.h>
#include <fcntl.h>
#include <time.h>
#include <unistd.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <string>

#include "window/window_state_store.h"

namespace {

using blox7::window::KeepFrameOnDisplay;
using blox7::window::LoadWindowState;
using blox7::window::PersistedWindowState;
using blox7::window::StoreWindowState;
using blox7::window::WindowArea;
using blox7::window::WindowFrame;
using blox7::window::WindowStateLoadResult;

int g_failures = 0;
int g_flushes = 0;

void Expect(bool ok, const std::string& what) {
  std::printf("%s  %s\n", ok ? "ok  " : "FAIL", what.c_str());
  if (!ok) ++g_failures;
}

double NowMs() {
  timespec t{};
  clock_gettime(CLOCK_MONOTONIC, &t);
  return static_cast<double>(t.tv_sec) * 1e3 + static_cast<double>(t.tv_nsec) / 1e6;
}

bool Same(const PersistedWindowState& a, const PersistedWindowState& b) {
  return a.x == b.x && a.y == b.y && a.width == b.width && a.height == b.height &&
         a.has_position == b.has_position && a.fullscreen == b.fullscreen && a.maximized == b.maximized &&
         a.configured_width == b.configured_width && a.configured_height == b.configured_height &&
         a.has_configured_size == b.has_configured_size;
}

int Leftovers(const std::filesystem::path& dir) {
  int count = 0;
  DIR* listing = opendir(dir.c_str());
  while (listing != nullptr) {
    const dirent* entry = readdir(listing);
    if (entry == nullptr) break;
    if (std::strncmp(entry->d_name, ".blox7-window-state.tmp.", 24) == 0) ++count;
  }
  if (listing != nullptr) closedir(listing);
  return count;
}

void Write(const std::filesystem::path& path, const char* text) {
  const int fd = open(path.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
  if (fd < 0) return;
  const ssize_t written = write(fd, text, std::strlen(text));
  (void)written;
  close(fd);
}

}  // namespace

extern "C" int fsync(int fd) {
  ++g_flushes;
  static const auto real = reinterpret_cast<int (*)(int)>(dlsym(RTLD_NEXT, "fsync"));
  return real != nullptr ? real(fd) : 0;
}

namespace {

void Placed(const char* what, const WindowArea& client, const WindowFrame& frame, const WindowArea& usable,
            const WindowArea& expected) {
  const WindowArea got = KeepFrameOnDisplay(client, frame, usable);
  char line[200];
  std::snprintf(line, sizeof line, "%s: %dx%d at %d,%d", what, got.width, got.height, got.x, got.y);
  Expect(got.x == expected.x && got.y == expected.y && got.width == expected.width && got.height == expected.height,
         line);
}

void FrameStaysOnTheDisplay() {
  const WindowFrame seven{8, 30, 8, 8};
  const WindowArea laptop{0, 0, 1366, 728};
  const WindowArea desktop{0, 0, 1920, 1040};
  Placed("the default size on a 1366x768 laptop", {43, 4, 1280, 720}, seven, laptop, {43, 30, 1280, 690});
  Placed("the laptop's own size", {0, 0, 1366, 768}, seven, laptop, {8, 30, 1350, 690});
  Placed("a saved 0,0 on a larger screen", {0, 0, 1600, 900}, seven, desktop, {0, 30, 1600, 900});
  Placed("a window that fits stays put", {320, 160, 1280, 720}, seven, desktop, {320, 160, 1280, 720});
  Placed("a window hanging off the right stays put", {1500, 700, 1280, 720}, seven, desktop, {1500, 700, 1280, 720});
  Placed("a taskbar on top", {100, 50, 1280, 720}, seven, {0, 40, 1920, 1040}, {100, 70, 1280, 720});
  Placed("a display on the left", {-1920, 0, 1920, 1080}, seven, {-1920, 0, 1920, 1040}, {-1912, 30, 1904, 1002});
  Placed("no frame", {0, 0, 1366, 728}, {}, laptop, {0, 0, 1366, 728});
}

}  // namespace

int main(int argc, char** argv) {
  if (argc < 2) {
    std::printf("usage: windowstate <empty directory>\n");
    return 2;
  }
  FrameStaysOnTheDisplay();
  const std::filesystem::path dir = argv[1];
  const std::filesystem::path path = dir / "window-state.json";
  std::filesystem::remove(path);

  PersistedWindowState windowed;
  windowed.x = 140;
  windowed.y = -60;
  windowed.width = 1600;
  windowed.height = 900;
  windowed.has_position = true;
  windowed.maximized = true;
  windowed.configured_width = 1280;
  windowed.configured_height = 720;
  windowed.has_configured_size = true;
  Expect(StoreWindowState(path, windowed).ok(), "the window state saves");
  WindowStateLoadResult loaded = LoadWindowState(path);
  Expect(loaded.status.ok() && loaded.found && Same(loaded.state, windowed), "it loads back the same");

  PersistedWindowState fullscreen = windowed;
  fullscreen.fullscreen = true;
  fullscreen.maximized = false;
  Expect(StoreWindowState(path, fullscreen).ok(), "a second save replaces it");
  loaded = LoadWindowState(path);
  Expect(loaded.status.ok() && loaded.found && Same(loaded.state, fullscreen), "the second save is what loads");

  double longest = 0;
  for (int i = 0; i < 20; ++i) {
    windowed.x = i;
    const double start = NowMs();
    (void)StoreWindowState(path, windowed);
    longest = std::max(longest, NowMs() - start);
  }
  std::printf("      22 saves, longest %.2f ms\n", longest);
  Expect(g_flushes == 0, "saving the window state does not wait for the disk");
  Expect(Leftovers(dir) == 0, "no temporary files are left behind");

  Write(path, "{\"schema_version\":1,\"fullscreen\":tr");
  loaded = LoadWindowState(path);
  Expect(!loaded.status.ok() && !loaded.found, "a torn file is refused, the window opens with defaults");
  Write(path, "");
  loaded = LoadWindowState(path);
  Expect(!loaded.status.ok() && !loaded.found, "an empty file is refused too");
  std::filesystem::remove(path);
  std::printf("%s\n", g_failures == 0 ? "ok" : "FAILED");
  return g_failures == 0 ? 0 : 1;
}
