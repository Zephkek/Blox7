#include <SDL3/SDL.h>
#include <SDL3/SDL_vulkan.h>
#include <fcntl.h>
#include <unistd.h>

#include <cstdio>
#include <future>
#include <string>

#include "blox7/graphics/roblox_renderer_checks.h"

namespace {

using blox7::graphics::CheckVulkanDevice;
using blox7::graphics::VulkanDeviceCheck;

int g_failures = 0;

void Expect(bool ok, const std::string& what) {
  std::printf("%s  %s\n", ok ? "ok  " : "FAIL", what.c_str());
  if (!ok) ++g_failures;
}

int Count(const std::string& text, const std::string& word) {
  int count = 0;
  for (std::size_t at = text.find(word); at != std::string::npos;
       at = text.find(word, at + word.size())) {
    ++count;
  }
  return count;
}

std::string FirstDevice(const std::string& log) {
  const std::size_t line = log.find("[vulkan] device ");
  const std::size_t end =
      line == std::string::npos ? line : log.find(") driver ", line);
  return end == std::string::npos || end < 9 ? std::string()
                                             : log.substr(end - 9, 9);
}

}  // namespace

int main(int argc, char** argv) {
  std::setvbuf(stdout, nullptr, _IONBF, 0);
  if (argc < 2) {
    std::printf("usage: vulkanprobe <scratch file for stderr>\n");
    return 2;
  }
  std::fflush(stderr);
  const int saved = dup(2);
  const int sink = open(argv[1], O_CREAT | O_TRUNC | O_RDWR, 0644);
  if (saved < 0 || sink < 0 || dup2(sink, 2) < 0) {
    std::printf("FAIL  cannot redirect stderr\n");
    return 1;
  }
  std::future<VulkanDeviceCheck> pending =
      std::async(std::launch::async, &CheckVulkanDevice, std::string());
  const bool video = SDL_Init(SDL_INIT_VIDEO);
  SDL_Window* window =
      video ? SDL_CreateWindow("vulkanprobe", 64, 64,
                               SDL_WINDOW_VULKAN | SDL_WINDOW_HIDDEN)
            : nullptr;
  const VulkanDeviceCheck all = pending.get();
  std::fflush(stderr);
  dup2(saved, 2);
  const off_t printed = lseek(sink, 0, SEEK_END);
  close(sink);
  std::printf("%s", all.log.c_str());

  Expect(printed == 0,
         "the check prints nothing itself while it runs on a worker");
  Expect(window != nullptr,
         "the main thread made its SDL Vulkan window meanwhile");
  Expect(all.found, "a device Roblox would draw with is found");
  const int devices = Count(all.log, "[vulkan] device ");
  Expect(devices > 0, "the device lines come back in the log");
  Expect(Count(all.log, ": not the picked gpu") == 0,
         "no device is hidden without a pick");

  const std::string first = FirstDevice(all.log);
  const VulkanDeviceCheck picked = CheckVulkanDevice(first);
  Expect(picked.found, "picking " + first + " still finds it");
  Expect(Count(picked.log, ": not the picked gpu") == devices - 1,
         "picking " + first + " hides every other device");

  const VulkanDeviceCheck absent = CheckVulkanDevice("ffff:ffff");
  Expect(absent.found && Count(absent.log, ": not the picked gpu") == 0,
         "a pick that is not installed hides nothing");

  Expect(SDL_Vulkan_GetVkGetInstanceProcAddr() != nullptr,
         "the window's own Vulkan loader still works after the checks");
  if (window != nullptr) {
    SDL_DestroyWindow(window);
  }
  SDL_Quit();
  std::printf("%s\n", g_failures == 0 ? "ok" : "FAILED");
  return g_failures == 0 ? 0 : 1;
}
