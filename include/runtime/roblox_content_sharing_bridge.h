#ifndef BLOX7_RUNTIME_ROBLOX_CONTENT_SHARING_BRIDGE_H_
#define BLOX7_RUNTIME_ROBLOX_CONTENT_SHARING_BRIDGE_H_

#include <jni.h>

#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "blox7/status.h"
#include "runtime/roblox_game_session_native_adapter.h"
#include "runtime/roblox_web_view_bridge.h"

namespace blox7 {
namespace runtime {

struct RobloxContentSharingSink {
  void* context = nullptr;
  void (*copy_text)(void* context, std::string text) = nullptr;
  bool valid() const { return copy_text != nullptr; }
};

class RobloxContentSharingBridge final {
 public:
  RobloxContentSharingBridge(JniEnvironmentProvider environment, RobloxWebViewMessageBusSymbols symbols,
                             RobloxWebViewMessageBusObjects objects, RobloxContentSharingSink sink);
  ~RobloxContentSharingBridge();
  RobloxContentSharingBridge(const RobloxContentSharingBridge&) = delete;
  RobloxContentSharingBridge& operator=(const RobloxContentSharingBridge&) = delete;

  Status Initialize();
  Status Shutdown();

 private:
  struct Target;
  struct Subscription {
    std::shared_ptr<Target> target;
    jobject callback = nullptr;
    jobject connection = nullptr;
    jlong handle = 0;
  };

  static void RawMessageCallback(void* context, JNIEnv* env, jstring message);
  void Release(JNIEnv* env, std::vector<Subscription>* subscriptions);

  const JniEnvironmentProvider environment_;
  const RobloxWebViewMessageBusSymbols symbols_;
  const RobloxWebViewMessageBusObjects objects_;
  const RobloxContentSharingSink sink_;
  std::mutex mutex_;
  std::vector<Subscription> subscriptions_;
};

}  // namespace runtime
}  // namespace blox7

#endif
