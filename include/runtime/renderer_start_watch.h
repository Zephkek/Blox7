#ifndef BLOX7_RUNTIME_RENDERER_START_WATCH_H_
#define BLOX7_RUNTIME_RENDERER_START_WATCH_H_

#include <mutex>
#include <string>
#include <string_view>

namespace blox7 {
namespace runtime {

class RendererStartWatch {
 public:
  std::string Observe(std::string_view line, bool vulkan);
  std::string ObserveDirect3D9(std::string_view line);

 private:
  std::mutex mutex_;
  std::string reason_;
  std::string other_reason_;
};

}  // namespace runtime
}  // namespace blox7

#endif  // BLOX7_RUNTIME_RENDERER_START_WATCH_H_
