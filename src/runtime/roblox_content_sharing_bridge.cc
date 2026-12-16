#include "runtime/roblox_content_sharing_bridge.h"

#include <cstdio>
#include <utility>

#include "runtime/roblox_content_sharing.h"

namespace blox7 {
namespace runtime {
namespace {

constexpr char kMessageBusClass[] = "com/roblox/universalapp/messagebus/MessageBus";
constexpr char kConnectionPointerField[] = "a";
constexpr char kProtocolName[] = "ExternalContentSharing";

Status JniFailure(JNIEnv* env, const char* operation) {
  if (env->ExceptionCheck() == JNI_FALSE) return Status::Ok();
  env->ExceptionClear();
  return Status::Error(StatusCode::kPlatformError, std::string(operation) + " raised a JNI exception");
}

}  // namespace

struct RobloxContentSharingBridge::Target {
  std::mutex mutex;
  RobloxContentSharingBridge* bridge = nullptr;
  std::string method;
};

RobloxContentSharingBridge::RobloxContentSharingBridge(JniEnvironmentProvider environment,
                                                       RobloxWebViewMessageBusSymbols symbols,
                                                       RobloxWebViewMessageBusObjects objects,
                                                       RobloxContentSharingSink sink)
    : environment_(environment), symbols_(symbols), objects_(objects), sink_(sink) {}

RobloxContentSharingBridge::~RobloxContentSharingBridge() { (void)Shutdown(); }

void RobloxContentSharingBridge::RawMessageCallback(void* context, JNIEnv* env, jstring message) {
  auto* target = static_cast<Target*>(context);
  if (target == nullptr || env == nullptr || message == nullptr) return;
  const jsize length = env->GetStringUTFLength(message);
  if (length <= 0 || static_cast<std::size_t>(length) > 2 * kMaximumCopiedTextBytes) return;
  const char* chars = env->GetStringUTFChars(message, nullptr);
  if (chars == nullptr) return;
  const std::string payload(chars, static_cast<std::size_t>(length));
  env->ReleaseStringUTFChars(message, chars);
  std::lock_guard<std::mutex> lock(target->mutex);
  if (target->bridge == nullptr) return;
  std::string text;
  if (!ContentSharingTextToCopy(target->method, payload, &text)) {
    std::fprintf(stderr, "  [share] %s.%s had no text to copy\n", kProtocolName, target->method.c_str());
    return;
  }
  target->bridge->sink_.copy_text(target->bridge->sink_.context, std::move(text));
}

Status RobloxContentSharingBridge::Initialize() {
  if (!environment_.valid() || !sink_.valid() || symbols_.get_message_id == nullptr ||
      symbols_.subscribe_raw == nullptr || symbols_.delete_connection == nullptr ||
      objects_.message_bus == nullptr || objects_.create_raw_callback == nullptr ||
      objects_.clear_raw_callback == nullptr) {
    return Status::Error(StatusCode::kFailedPrecondition, "ExternalContentSharing bridge is incomplete");
  }
  std::lock_guard<std::mutex> lock(mutex_);
  if (!subscriptions_.empty()) return Status::Ok();
  JNIEnv* env = nullptr;
  Status status = environment_.Acquire(&env);
  if (!status.ok()) return status;
  jclass message_bus_class = env->FindClass(kMessageBusClass);
  jstring protocol = env->NewStringUTF(kProtocolName);
  status = JniFailure(env, "prepare ExternalContentSharing");
  if (status.ok() && (message_bus_class == nullptr || protocol == nullptr))
    status = Status::Error(StatusCode::kUnavailable, "MessageBus class is unavailable");
  std::vector<Subscription> subscriptions;
  for (const char* method : kContentSharingMethods) {
    if (!status.ok()) break;
    jstring method_name = env->NewStringUTF(method);
    jstring message_id = method_name != nullptr
                             ? symbols_.get_message_id(env, message_bus_class, protocol, method_name)
                             : nullptr;
    status = JniFailure(env, "resolve ExternalContentSharing message id");
    if (status.ok() && message_id == nullptr)
      status = Status::Error(StatusCode::kUnavailable, "ExternalContentSharing message id is null");
    Subscription subscription;
    if (status.ok()) {
      subscription.target = std::make_shared<Target>();
      subscription.target->bridge = this;
      subscription.target->method = method;
      jobject local_callback = objects_.create_raw_callback(objects_.callback_factory_context,
                                                            subscription.target, &RawMessageCallback);
      subscription.callback = local_callback != nullptr ? env->NewGlobalRef(local_callback) : nullptr;
      if (local_callback != nullptr) env->DeleteLocalRef(local_callback);
      status = JniFailure(env, "retain ExternalContentSharing callback");
      if (status.ok() && subscription.callback == nullptr)
        status = Status::Error(StatusCode::kUnavailable, "could not retain ExternalContentSharing callback");
    }
    if (status.ok()) {
      jobject local_connection =
          symbols_.subscribe_raw(env, objects_.message_bus, message_id, subscription.callback, JNI_FALSE);
      status = JniFailure(env, "subscribe to ExternalContentSharing");
      if (status.ok() && local_connection != nullptr) {
        jclass connection_class = env->GetObjectClass(local_connection);
        jfieldID pointer_field =
            connection_class != nullptr ? env->GetFieldID(connection_class, kConnectionPointerField, "J") : nullptr;
        subscription.handle = pointer_field != nullptr ? env->GetLongField(local_connection, pointer_field) : 0;
        if (connection_class != nullptr) env->DeleteLocalRef(connection_class);
        subscription.connection = subscription.handle != 0 ? env->NewGlobalRef(local_connection) : nullptr;
        status = JniFailure(env, "retain ExternalContentSharing connection");
      }
      if (local_connection != nullptr) env->DeleteLocalRef(local_connection);
      if (status.ok() && subscription.connection == nullptr)
        status = Status::Error(StatusCode::kUnavailable, "ExternalContentSharing subscription failed");
    }
    if (message_id != nullptr) env->DeleteLocalRef(message_id);
    if (method_name != nullptr) env->DeleteLocalRef(method_name);
    if (subscription.target != nullptr) subscriptions.push_back(std::move(subscription));
  }
  if (protocol != nullptr) env->DeleteLocalRef(protocol);
  if (message_bus_class != nullptr) env->DeleteLocalRef(message_bus_class);
  if (!status.ok()) {
    Release(env, &subscriptions);
    return status;
  }
  subscriptions_ = std::move(subscriptions);
  return Status::Ok();
}

void RobloxContentSharingBridge::Release(JNIEnv* env, std::vector<Subscription>* subscriptions) {
  for (Subscription& subscription : *subscriptions) {
    {
      std::lock_guard<std::mutex> target_lock(subscription.target->mutex);
      subscription.target->bridge = nullptr;
    }
    if (subscription.connection != nullptr && subscription.handle != 0) {
      symbols_.delete_connection(env, subscription.connection, subscription.handle);
      (void)JniFailure(env, "disconnect ExternalContentSharing");
    }
    if (subscription.callback != nullptr)
      objects_.clear_raw_callback(objects_.callback_factory_context, subscription.callback);
    if (subscription.connection != nullptr) env->DeleteGlobalRef(subscription.connection);
    if (subscription.callback != nullptr) env->DeleteGlobalRef(subscription.callback);
  }
  subscriptions->clear();
}

Status RobloxContentSharingBridge::Shutdown() {
  std::lock_guard<std::mutex> lock(mutex_);
  if (subscriptions_.empty()) return Status::Ok();
  JNIEnv* env = nullptr;
  const Status status = environment_.Acquire(&env);
  if (!status.ok()) {
    for (Subscription& subscription : subscriptions_) {
      std::lock_guard<std::mutex> target_lock(subscription.target->mutex);
      subscription.target->bridge = nullptr;
    }
    return status;
  }
  Release(env, &subscriptions_);
  return Status::Ok();
}

}  // namespace runtime
}  // namespace blox7
