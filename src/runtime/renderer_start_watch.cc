#include "runtime/renderer_start_watch.h"

namespace blox7 {
namespace runtime {
namespace {

constexpr std::string_view kSurface = "[FLog::SurfaceController] ";
constexpr std::string_view kVulkanFailed = "Mode 6 failed: ";
constexpr std::string_view kGlesFailed = "Mode 4 failed: ";
constexpr std::string_view kNoRenderer = "RenderView is NULL";

bool TakePrefix(std::string_view* text, std::string_view prefix) {
  if (text->substr(0, prefix.size()) != prefix) return false;
  text->remove_prefix(prefix.size());
  return true;
}

}  // namespace

std::string RendererStartWatch::Observe(std::string_view line, bool vulkan) {
  const std::size_t surface = line.find(kSurface);
  if (surface == line.npos) return {};
  line.remove_prefix(surface + kSurface.size());
  const std::scoped_lock lock(mutex_);
  if (TakePrefix(&line, vulkan ? kVulkanFailed : kGlesFailed)) {
    const std::size_t last = line.find_last_not_of(". \r\n");
    reason_ = line.substr(0, last == line.npos ? 0 : last + 1);
    return {};
  }
  if (!TakePrefix(&line, kNoRenderer) || reason_.empty()) return {};
  return "Roblox couldn't start its graphics: " + reason_ +
         ". Pick another renderer in Settings. If you added fast flags, press "
         "Reset all on the Flags tab.";
}

}  // namespace runtime
}  // namespace blox7
