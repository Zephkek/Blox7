#include <jni.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

#include <chrono>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <memory>
#include <string>
#include <thread>

#include "jnivm/jnivm.h"
#include "runtime/external_launch_broker.h"

namespace {

using blox7::StatusCode;
using blox7::runtime::ExternalLaunchBroker;
using blox7::runtime::ExternalLaunchBrokerOptions;
using blox7::runtime::NoteOwnerSignedIn;
using blox7::runtime::OwnerMakesRoom;
using blox7::runtime::RobloxExperienceLaunchRequest;

int g_failed;

void check(bool ok, const char* what) {
  std::printf("%s %s\n", ok ? "ok  " : "FAIL", what);
  if (!ok) g_failed = 1;
}

RobloxExperienceLaunchRequest join(const char* json) {
  RobloxExperienceLaunchRequest request;
  if (!blox7::runtime::ParseRobloxExperienceLaunchJson(json, &request).ok()) std::printf("FAIL bad test join\n");
  return request;
}

int taken(ExternalLaunchBroker& broker) {
  int count = 0;
  (void)broker.Drain({&count,
                      [](void* context, const RobloxExperienceLaunchRequest&) {
                        ++*static_cast<int*>(context);
                        return blox7::Status::Ok();
                      }},
                     8);
  return count;
}

void answer_like_update_10(const std::string& path) {
  const int listener = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);
  sockaddr_un address{};
  address.sun_family = AF_UNIX;
  std::strcpy(address.sun_path, path.c_str());
  if (bind(listener, reinterpret_cast<sockaddr*>(&address), sizeof address) != 0 || listen(listener, 1) != 0) return;
  std::thread([listener] {
    const int peer = accept(listener, nullptr, nullptr);
    char packet[256];
    (void)recv(peer, packet, sizeof packet, 0);
    const unsigned char invalid[5] = {'M', 'T', 'L', '1', 1};
    (void)send(peer, invalid, sizeof invalid, 0);
    close(peer);
    close(listener);
  }).detach();
}

}  // namespace

int main() {
  const std::filesystem::path root = "/tmp/makeroom";
  std::filesystem::remove_all(root);
  mkdir(root.c_str(), 0700);
  ExternalLaunchBrokerOptions options;
  options.socket_path = root / "launch.sock";
  options.forwarding_timeout_ms = 300;
  const auto ask = [&] { return ExternalLaunchBroker::AskOwnerToMakeRoom(options).code(); };

  const auto started = std::chrono::steady_clock::now();
  check(ask() == StatusCode::kUnavailable, "without an open Blox7 there is nobody to ask");
  check(std::chrono::steady_clock::now() - started < std::chrono::seconds(2), "and that is clear in no time");

  answer_like_update_10(options.socket_path.string());
  check(ask() == StatusCode::kInvalidArgument, "one that is too old for the question says so");
  std::filesystem::remove(options.socket_path);

  std::shared_ptr<ExternalLaunchBroker> owner;
  check(ExternalLaunchBroker::StartOwnerAfterLockAcquired(options, &owner).ok(), "Blox7 is open");
  check(ask() == StatusCode::kFailedPrecondition && !OwnerMakesRoom(), "signed in it stays open");
  check(ExternalLaunchBroker::ForwardToOwner(options, join("{\"placeId\":1818}")).ok() && taken(*owner) == 1,
        "and takes the join instead");

  NoteOwnerSignedIn(false);
  check(ExternalLaunchBroker::ForwardToOwner(options, join("{\"placeId\":1818}")).ok() && taken(*owner) == 1 &&
            !OwnerMakesRoom(),
        "signed out it still takes a join that brings no sign-in");
  NoteOwnerSignedIn(true);
  check(ask() == StatusCode::kFailedPrecondition && !OwnerMakesRoom(), "after a sign-in it stays open");

  auto vm = std::make_shared<jnivm::VM>();
  JNIEnv* env = nullptr;
  vm->GetJavaVM()->AttachCurrentThread(reinterpret_cast<void**>(&env), nullptr);
  vm->SetRobloxSignedInHook(&NoteOwnerSignedIn);
  jclass helper_class = env->FindClass("com/roblox/client/startup/NativeHelper");
  jobject helper = env->AllocObject(helper_class);
  jmethodID logged_in = env->GetMethodID(helper_class, "gameActivity_onDidLogInReceived", "(Ljava/lang/String;)V");
  jmethodID logged_out = env->GetMethodID(helper_class, "gameActivity_onDidLogOutReceived", "()V");
  env->CallVoidMethod(helper, logged_out);
  env->CallVoidMethod(helper, logged_in, env->NewStringUTF("{}"));
  check(ask() == StatusCode::kFailedPrecondition && !OwnerMakesRoom(), "a log out and a new log in leave it open");
  const jvalue nothing{};
  env->CallVoidMethodA(helper, logged_out, &nothing);
  check(ask() == StatusCode::kOk && OwnerMakesRoom(), "after a log out it makes room");
  check(ask() == StatusCode::kOk, "asking again gets the same answer");

  owner.reset();
  check(ask() == StatusCode::kUnavailable, "once closed it no longer answers");
  std::filesystem::remove_all(root);
  std::printf(g_failed ? "FAILED\n" : "ok\n");
  return g_failed;
}
