#include <SDL3/SDL_init.h>
#include <fcntl.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>

#include "window/window.h"

extern char** environ;

namespace {

int g_failures = 0;

void Expect(bool ok, const std::string& what) {
  std::printf("%s  %s\n", ok ? "ok  " : "FAIL", what.c_str());
  if (!ok) ++g_failures;
}

std::string Read(const std::filesystem::path& path) {
  std::ifstream file(path, std::ios::binary);
  return std::string(std::istreambuf_iterator<char>(file),
                     std::istreambuf_iterator<char>());
}

bool Has(const std::string& text, const char* line) {
  return text.find(line) != std::string::npos;
}

std::string Start(const char* self, const std::filesystem::path& log,
                  const char* how = "start") {
  const int out = open(log.c_str(), O_CREAT | O_TRUNC | O_WRONLY, 0644);
  posix_spawn_file_actions_t actions;
  posix_spawn_file_actions_init(&actions);
  posix_spawn_file_actions_adddup2(&actions, out, 1);
  posix_spawn_file_actions_adddup2(&actions, out, 2);
  char* const arguments[] = {const_cast<char*>(self), const_cast<char*>(how),
                             nullptr};
  pid_t child = -1;
  int status = -1;
  if (posix_spawn(&child, self, &actions, nullptr, arguments, environ) == 0) {
    waitpid(child, &status, 0);
  }
  posix_spawn_file_actions_destroy(&actions);
  close(out);
  return Read(log);
}

constexpr char kDriverFailed[] =
    "SDL_CreateWindow failed; retrying OpenGL ES through ANGLE";
constexpr char kStartedOnAngle[] =
    "the graphics driver had no OpenGL ES 3.0 last time, starting on ANGLE";
constexpr char kAngleMoved[] = "ANGLE draws on another GPU or driver";
constexpr char kAngleFailedFirst[] =
    "failed on ANGLE; retrying the graphics driver's OpenGL ES";
constexpr char kFromAngle[] = "OpenGL ES from ANGLE";
constexpr char kFromDriver[] = "OpenGL ES from the graphics driver";
constexpr char kNoGles3[] = "no OpenGL ES 3.0 from the graphics driver or";
constexpr char kDriverBusy[] =
    "no retry on the graphics driver (SDL video is still in use)";

}  // namespace

int main(int argc, char** argv) {
  std::setvbuf(stdout, nullptr, _IONBF, 0);
  if (argc > 1 && (std::strcmp(argv[1], "start") == 0 ||
                   std::strcmp(argv[1], "busy") == 0)) {
    if (std::strcmp(argv[1], "busy") == 0) {
      SDL_InitSubSystem(SDL_INIT_VIDEO);
    }
    const bool ok = blox7::window::Init(320, 200, "anglefallback");
    std::fprintf(stderr, "init %s\n", ok ? "ok" : "failed");
    if (ok) {
      blox7::window::Shutdown();
    }
    return ok ? 0 : 1;
  }
  if (argc < 3) {
    std::printf("usage: anglefallback <empty state folder> <this program>\n");
    return 2;
  }
  const std::filesystem::path state = argv[1];
  const std::filesystem::path marker = state / "angle-fallback";
  const std::filesystem::path log = state / "start.log";
  std::filesystem::create_directories(state);
  std::filesystem::remove(marker);
  setenv("BLOX7_STATE_ROOT", state.c_str(), 1);
  setenv("BLOX7_GRAPHICS_BACKEND", "opengl", 1);
  setenv("BLOX7_ANGLE_SHADER_CACHE", "0", 1);
  unsetenv("BLOX7_ANGLE");
  unsetenv("BLOX7_VULKAN_DEVICE");
  setenv("SDL_OPENGL_LIBRARY", "blox7-no-such-opengl.dll", 1);

  std::string out = Start(argv[2], log);
  const std::string first = Read(marker);
  Expect(Has(out, kDriverFailed) && Has(out, kFromAngle) &&
             Has(out, "init ok"),
         "a driver without OpenGL ES falls back to ANGLE");
  Expect(first.rfind("\nANGLE (", 0) == 0,
         "the fallback is remembered with the GPU ANGLE drew on");

  out = Start(argv[2], log);
  Expect(Has(out, kStartedOnAngle) && !Has(out, kDriverFailed) &&
             Has(out, kFromAngle) && Has(out, "init ok"),
         "the next start goes to ANGLE without trying the driver");
  Expect(Read(marker) == first, "the remembered fallback stays as it was");

  setenv("BLOX7_VULKAN_DEVICE", "ffff:ffff", 1);
  out = Start(argv[2], log);
  Expect(Has(out, kDriverFailed) && !Has(out, kStartedOnAngle),
         "picking another GPU tries the driver again");
  Expect(Read(marker).rfind("ffff:ffff\nANGLE (", 0) == 0,
         "and remembers the fallback for that GPU");
  unsetenv("BLOX7_VULKAN_DEVICE");
  std::ofstream(marker, std::ios::trunc) << "\nANGLE (an older driver)\n";

  out = Start(argv[2], log);
  Expect(Has(out, kStartedOnAngle) && Has(out, kAngleMoved) &&
             Has(out, "init ok"),
         "a driver update is noticed while ANGLE draws");
  Expect(!std::filesystem::exists(marker),
         "so the next start tries the driver again");

  out = Start(argv[2], log);
  Expect(Has(out, kDriverFailed) && Read(marker) == first,
         "which falls back and remembers it again");

  unsetenv("SDL_OPENGL_LIBRARY");
  setenv("BLOX7_ANGLE_FEATURE_LEVEL", "9_3", 1);
  out = Start(argv[2], log);
  Expect(Has(out, kStartedOnAngle) && Has(out, kAngleFailedFirst) &&
             Has(out, kFromDriver) && Has(out, "init ok"),
         "when ANGLE fails first, the driver still gets its turn");
  Expect(!std::filesystem::exists(marker), "and the fallback is forgotten");

  std::ofstream(marker, std::ios::trunc) << first;
  setenv("SDL_OPENGL_LIBRARY", "blox7-no-such-opengl.dll", 1);
  out = Start(argv[2], log);
  Expect(Has(out, kAngleFailedFirst) && Has(out, kNoGles3) &&
             Has(out, "init failed") && !Has(out, "retrying OpenGL ES through"),
         "when both fail, the start fails once with the usual line");
  Expect(!std::filesystem::exists(marker), "without a fallback left behind");

  std::ofstream(marker, std::ios::trunc) << first;
  out = Start(argv[2], log, "busy");
  Expect(Has(out, kStartedOnAngle) && Has(out, kDriverBusy) &&
             Has(out, "init failed") && !Has(out, kNoGles3),
         "when the driver cannot get its turn, the start fails without "
         "blaming the GPU");

  std::printf("%s\n", g_failures == 0 ? "ok" : "FAILED");
  return g_failures == 0 ? 0 : 1;
}
