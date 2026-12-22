#include "runtime/renderer_start_watch.h"

namespace blox7 {
namespace runtime {
namespace {

constexpr std::string_view kSurface = "[FLog::SurfaceController] ";
constexpr std::string_view kVulkanFailed = "Mode 6 failed: ";
constexpr std::string_view kGlesFailed = "Mode 4 failed: ";
constexpr std::string_view kDirect3D9Failed = "Mode 2 failed: ";
constexpr std::string_view kModeFailed = "Mode ";
constexpr std::string_view kFailed = " failed: ";
constexpr std::string_view kNoRenderer = "RenderView is NULL";

bool TakePrefix(std::string_view* text, std::string_view prefix) {
  if (text->substr(0, prefix.size()) != prefix) return false;
  text->remove_prefix(prefix.size());
  return true;
}

std::string Reason(std::string_view text) {
  const std::size_t last = text.find_last_not_of(". \r\n");
  return std::string(text.substr(0, last == text.npos ? 0 : last + 1));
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

std::string RendererStartWatch::ObserveDirect3D9(std::string_view line) {
  const std::size_t surface = line.find(kSurface);
  if (surface == line.npos) return {};
  line.remove_prefix(surface + kSurface.size());
  const std::scoped_lock lock(mutex_);
  if (TakePrefix(&line, kDirect3D9Failed)) {
    const std::string reason = Reason(line);
    return reason.empty() ? std::string("the device couldn't be created")
                          : reason;
  }
  if (TakePrefix(&line, kModeFailed)) {
    const std::size_t digits = line.find_first_not_of("0123456789");
    if (digits != 0 && digits != line.npos) {
      line.remove_prefix(digits);
      if (TakePrefix(&line, kFailed)) other_reason_ = Reason(line);
    }
    return {};
  }
  if (!TakePrefix(&line, kNoRenderer)) return {};
  return other_reason_.empty()
             ? std::string("Roblox never asked for Direct3D 9")
             : "Roblox never asked for Direct3D 9 (" + other_reason_ + ")";
}

}  // namespace runtime
}  // namespace blox7
