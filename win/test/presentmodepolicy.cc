#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

#include "blox7/graphics/present_mode_policy.h"

namespace {

using blox7::graphics::FilterPresentModes;
using blox7::graphics::PreferSwapchainMinImageCount;
using blox7::graphics::PresentModePolicy;
using blox7::graphics::ResolvePresentModePolicy;

int g_failures = 0;

void Expect(bool ok, const std::string& what) {
  std::printf("%s  %s\n", ok ? "ok  " : "FAIL", what.c_str());
  if (!ok) ++g_failures;
}

void ExpectImages(VkPresentModeKHR mode, uint32_t requested, uint32_t min_images, uint32_t max_images,
                  uint32_t expected) {
  const uint32_t got = PreferSwapchainMinImageCount(mode, requested, min_images, max_images);
  Expect(got == expected, std::string(blox7::graphics::PresentModeKhrName(mode)) + " asked " +
                              std::to_string(requested) + " (caps " + std::to_string(min_images) + ".." +
                              std::to_string(max_images) + ") gets " + std::to_string(got) + ", wanted " +
                              std::to_string(expected));
}

}  // namespace

int main() {
  ExpectImages(VK_PRESENT_MODE_IMMEDIATE_KHR, 3, 2, 8, 3);
  ExpectImages(VK_PRESENT_MODE_FIFO_KHR, 3, 2, 8, 3);
  ExpectImages(VK_PRESENT_MODE_FIFO_RELAXED_KHR, 3, 2, 8, 3);
  ExpectImages(VK_PRESENT_MODE_MAILBOX_KHR, 3, 2, 8, 3);
  ExpectImages(VK_PRESENT_MODE_MAILBOX_KHR, 2, 2, 8, 3);
  ExpectImages(VK_PRESENT_MODE_FIFO_KHR, 2, 2, 8, 2);
  ExpectImages(VK_PRESENT_MODE_IMMEDIATE_KHR, 2, 3, 8, 3);
  ExpectImages(VK_PRESENT_MODE_IMMEDIATE_KHR, 3, 4, 0, 4);
  ExpectImages(VK_PRESENT_MODE_MAILBOX_KHR, 2, 2, 2, 2);
  ExpectImages(VK_PRESENT_MODE_FIFO_KHR, 5, 2, 3, 3);

  Expect(ResolvePresentModePolicy("auto", "-1") == PresentModePolicy::kHostDefault, "defaults leave it to Roblox");
  Expect(ResolvePresentModePolicy("auto", "unlimited") == PresentModePolicy::kUnthrottled, "no limit is unthrottled");
  Expect(ResolvePresentModePolicy("off", "60") == PresentModePolicy::kUnthrottled, "vsync off is unthrottled");
  Expect(ResolvePresentModePolicy("on", "-1") == PresentModePolicy::kVsync, "vsync on");
  Expect(ResolvePresentModePolicy("auto", "-1", "mailbox") == PresentModePolicy::kMailbox, "an explicit mode wins");

  const std::vector<VkPresentModeKHR> nvidia = {VK_PRESENT_MODE_FIFO_KHR, VK_PRESENT_MODE_FIFO_RELAXED_KHR,
                                                VK_PRESENT_MODE_MAILBOX_KHR, VK_PRESENT_MODE_IMMEDIATE_KHR};
  const std::vector<VkPresentModeKHR> fifo_only = {VK_PRESENT_MODE_FIFO_KHR};
  Expect(FilterPresentModes(PresentModePolicy::kVsync, nvidia) ==
             std::vector<VkPresentModeKHR>{VK_PRESENT_MODE_MAILBOX_KHR},
         "vsync picks mailbox where it exists");
  Expect(FilterPresentModes(PresentModePolicy::kUnthrottled, nvidia) ==
             std::vector<VkPresentModeKHR>{VK_PRESENT_MODE_IMMEDIATE_KHR},
         "unthrottled picks immediate");
  Expect(FilterPresentModes(PresentModePolicy::kMailbox, fifo_only) == fifo_only,
         "an unsupported explicit mode falls back to fifo");
  Expect(FilterPresentModes(PresentModePolicy::kHostDefault, nvidia) == nvidia, "defaults pass every mode through");

  std::printf("%s: %d failure(s)\n", g_failures == 0 ? "PASS" : "FAIL", g_failures);
  return g_failures == 0 ? 0 : 1;
}
