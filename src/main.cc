#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <future>
#include <iostream>
#include <iterator>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "compat/elf_build_id.h"

#include "compat/host_abi_profile.h"
#include "compat/payload_compatibility.h"
#include "legacy/legacy_runtime.h"
#include "libc_shim/libc_shim.h"
#include "blox7/audio/fmod_jni_audio_bridge.h"
#include "blox7/audio/webrtc_jni_audio_bridge.h"
#include "blox7/audio/roblox_output_device_bridge.h"
#include "blox7/graphics/roblox_renderer_checks.h"
#include "blox7/platform/android_log_observer.h"
#include "runtime/auth_runtime_composition.h"
#include "runtime/ca_bundle.h"
#include "runtime/command_line.h"
#include "runtime/crash_report_policy.h"
#include "runtime/d3d9_failure.h"
#include "runtime/device_memory_profile.h"
#include "runtime/direct3d9_start.h"
#include "runtime/environment.h"
#include "runtime/external_launch_broker.h"
#include "runtime/fleasion.h"
#include "runtime/game_cache_policy.h"
#include "runtime/graphics_launch_policy.h"
#include "runtime/luau_codegen_policy.h"
#include "runtime/memory_limit.h"
#include "runtime/payload_update_preflight.h"
#include "runtime/performance_policy.h"
#include "runtime/platform_cache_migration.h"
#include "runtime/process_diagnostics.h"
#include "runtime/renderer_start_watch.h"
#include "runtime/reshade_policy.h"
#include "runtime/roblox_cookie_store.h"
#include "runtime/roblox_desktop_app_policy.h"
#include "runtime/roblox_experience_launch_bridge.h"
#include "runtime/roblox_fullscreen_runtime_bridge.h"
#include "runtime/roblox_launch_uri.h"
#include "runtime/roblox_user_agent.h"
#include "runtime/runtime_config_bootstrap.h"
#include "runtime/runtime_config_file.h"
#include "runtime/runtime_paths.h"
#include "runtime/session_log.h"
#include "runtime/single_instance_lock.h"
#include "runtime/supported_launch_policy.h"
#include "runtime/texture_memory_policy.h"
#include "runtime/webview_helper_launcher.h"
#include "services/auth_service.h"
#include "services/browser_tracker_service.h"
#include "services/client_settings_service.h"
#include "services/http_client.h"
#include "window/window.h"

extern "C" int __w32_ask(const char* message);
extern "C" [[noreturn]] void __w32_fatal(const char* message);
extern "C" void __w32_perf_finish();

namespace {

template <bool kVulkan>
void WatchRendererStart(int, const char*, const char* line) {
  static auto* const watch = new blox7::runtime::RendererStartWatch;
  if (line == nullptr || blox7::window::HasPresentedFrame()) return;
  const std::string failure = watch->Observe(line, kVulkan);
  if (!failure.empty()) __w32_fatal(failure.c_str());
}

void WatchDirect3D9Start(int, const char*, const char* line) {
  static auto* const watch = new blox7::runtime::RendererStartWatch;
  if (line == nullptr || blox7::window::HasPresentedFrame()) return;
  const std::string reason = watch->ObserveDirect3D9(line);
  if (!reason.empty()) {
    blox7::runtime::EndDirect3D9(
        "create", "Roblox couldn't start Direct3D 9: " + reason,
        blox7::runtime::Direct3D9FailureDetail());
  }
}

struct AndroidWindowBridgeContext {};

class ExternalLaunchBrokerScope final {
 public:
  ~ExternalLaunchBrokerScope() { (void)Shutdown(); }

  std::shared_ptr<blox7::runtime::ExternalLaunchBroker>& broker() {
    return broker_;
  }

  blox7::Status Shutdown() {
    if (broker_ == nullptr) {
      return blox7::Status::Ok();
    }
    blox7::runtime::ClearActiveExternalLaunchBroker(broker_.get());
    blox7::Status status = broker_->Shutdown();
    broker_.reset();
    return status;
  }

 private:
  std::shared_ptr<blox7::runtime::ExternalLaunchBroker> broker_;
};

bool QueueAndroidWindowFlags(void*, int flags, int mask) {
  return blox7::window::RequestFullscreenFromAndroidWindowFlags(flags, mask);
}

blox7::Status ShutdownPlatformBridges(jnivm::VM* vm) {
  if (vm == nullptr) {
    return blox7::Status::Error(blox7::StatusCode::kInvalidArgument,
                                   "platform bridge shutdown requires a VM");
  }
  vm->ClearAndroidWindowCallbacks();
  const blox7::Status voice_status =
      blox7::audio::ShutdownWebRtcJniAudioBridge(vm);
  const blox7::Status playback_status =
      blox7::audio::ShutdownFmodJniAudioBridge(vm);
  return !voice_status.ok() ? voice_status : playback_status;
}

void WipeString(std::string* value) {
  volatile char* bytes = value->data();
  for (std::size_t index = 0; index < value->size(); ++index) {
    bytes[index] = '\0';
  }
  value->clear();
}

class SecretString final {
 public:
  ~SecretString() { WipeString(&value); }

  std::string value;
};

std::uint32_t GameCacheLimitMb(const blox7::runtime::RuntimePaths& paths) {
  const std::filesystem::path kept = paths.state_root() / "game-cache-limit";
  std::error_code error;
  std::filesystem::space_info disk = std::filesystem::space(
      paths.android_data_root() / "rbx-storage", error);
  if (error) disk = std::filesystem::space(paths.data_root(), error);
  if (error) return 0;
  std::uint32_t previous = 0;
  std::ifstream(kept) >> previous;
  const std::uint32_t limit = blox7::runtime::CalculateGameCacheLimitMb(
      disk.capacity, disk.available, previous);
  if (limit != 0) {
    std::cout << "  [runtime] game cache limited to " << limit << " MB, "
              << (disk.available >> 30) << " of " << (disk.capacity >> 30)
              << " GB are free on its disk\n";
  }
  if (limit != 0 && limit != previous) {
    std::ofstream(kept, std::ios::trunc) << limit << '\n';
  } else if (limit == 0 && previous != 0) {
    std::filesystem::remove(kept, error);
  }
  return limit;
}

std::string AccountName(const blox7::services::AuthIdentity& identity) {
  if (identity.display_name.empty() ||
      identity.display_name == identity.username) {
    return identity.username;
  }
  return identity.display_name + " (@" + identity.username + ")";
}

constexpr std::string_view kWebsiteSignInUserAgent = "Roblox/WinInet";

void EndSessionInBackground(std::string cookie_header) {
  std::thread([http_client = std::make_unique<blox7::services::CurlHttpClient>(),
               cookie = std::move(cookie_header)]() mutable {
    blox7::services::AuthService auth_service(*http_client);
    auth_service.set_user_agent(std::string(kWebsiteSignInUserAgent));
    (void)auth_service.EndSession(cookie);
    WipeString(&cookie);
  }).detach();
}

jnivm::RobloxAuthIdentity CheckedIdentity(
    const blox7::services::AuthIdentity& identity) {
  return {identity.user_id, identity.username, identity.display_name};
}

std::optional<blox7::runtime::CheckedRobloxSession> SignInFromWebsite(
    const blox7::runtime::RuntimePaths& paths, std::string* ticket,
    std::int64_t launch_time_ms) {
  if (ticket->empty()) {
    return std::nullopt;
  }
  blox7::services::CurlHttpClient http_client;
  blox7::services::AuthService auth_service(http_client);
  auth_service.set_user_agent(std::string(kWebsiteSignInUserAgent));
  blox7::services::TicketRedemption redeemed =
      auth_service.RedeemAuthenticationTicket(*ticket);
  WipeString(ticket);
  if (!redeemed) {
    std::cout << "  [auth] roblox.com sign-in failed (HTTP "
              << redeemed.http_status << ")\n";
    return std::nullopt;
  }
  if (launch_time_ms > 0) {
    const std::int64_t now_ms =
        std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::system_clock::now().time_since_epoch())
            .count();
    std::cout << "  [auth] roblox.com sign-in came through "
              << (now_ms - launch_time_ms) << " ms after the click\n";
  }
  const blox7::services::AuthSession website =
      auth_service.ResolveSession(redeemed.cookie_header);
  bool saved_found = false;
  blox7::services::AuthSession saved_session;
  std::string saved_credential;
  if (website.status == blox7::services::AuthSessionStatus::kAuthenticated) {
    blox7::runtime::StoredCookie saved =
        blox7::runtime::LoadManagedRobloxCookie(
            paths.cookie_file(), *blox7::runtime::OpenRobloxSecretStore());
    if (saved.status == blox7::runtime::StoredCookieStatus::kFound) {
      saved_found = true;
      saved_session = auth_service.ResolveSession(saved.value);
      std::string value =
          blox7::services::AuthService::ExtractRoblosecurityValue(saved.value);
      saved_credential = ".ROBLOSECURITY=" + value;
      WipeString(&value);
    }
    WipeString(&saved.value);
  }
  const bool signed_in =
      saved_session.status == blox7::services::AuthSessionStatus::kAuthenticated;
  bool adopted = false;
  if (website.status != blox7::services::AuthSessionStatus::kAuthenticated) {
    std::cout << "  [auth] roblox.com sign-in failed, the new session was "
                 "refused\n";
  } else if (saved_found && saved_session.status ==
                                blox7::services::AuthSessionStatus::kUnavailable) {
    std::cout << "  [auth] kept the saved Blox7 sign-in, it couldn't be "
                 "checked\n";
  } else if (signed_in &&
             saved_session.identity.user_id == website.identity.user_id) {
    std::cout << "  [auth] roblox.com is signed in to the same account\n";
  } else if (signed_in &&
             __w32_ask(("This Roblox link is for " +
                        AccountName(website.identity) +
                        ", Blox7 is signed in as " +
                        AccountName(saved_session.identity) +
                        ".\n\nSwitch Blox7 to " +
                        AccountName(website.identity) + "?")
                           .c_str()) != 1) {
    std::cout << "  [auth] kept the Blox7 account\n";
  } else if (!blox7::runtime::PersistRobloxCookie(paths.cookie_file(),
                                                     redeemed.cookie_header)) {
    std::cerr << "  [auth] the roblox.com session couldn't be saved\n";
  } else {
    adopted = true;
    std::cout << "  [auth] signed in with the roblox.com account\n";
  }
  std::optional<blox7::runtime::CheckedRobloxSession> checked;
  if (adopted) {
    checked = blox7::runtime::CheckedRobloxSession{
        blox7::runtime::SecureRobloxCredential(redeemed.cookie_header),
        CheckedIdentity(website.identity)};
  } else if (signed_in) {
    checked = blox7::runtime::CheckedRobloxSession{
        blox7::runtime::SecureRobloxCredential(saved_credential),
        CheckedIdentity(saved_session.identity)};
  }
  WipeString(&saved_credential);
  if (!adopted) {
    EndSessionInBackground(redeemed.cookie_header);
  }
  WipeString(&redeemed.cookie_header);
  return checked;
}

bool TakeOverWhenSignedOut(
    const blox7::runtime::ProcessEnvironment& environment,
    const blox7::runtime::RuntimePaths& paths,
    blox7::runtime::ExternalLaunchBrokerOptions* options,
    blox7::runtime::SingleInstanceLock* lock) {
  using Clock = std::chrono::steady_clock;
  const std::chrono::milliseconds patience(options->forwarding_timeout_ms);
  const Clock::time_point latest = Clock::now() + 5 * patience;
  Clock::time_point give_up = Clock::now() + patience;
  Clock::time_point next_ask;
  blox7::runtime::ExternalLaunchBrokerOptions ask = *options;
  ask.forwarding_timeout_ms = 200;
  while (lock->already_running() && Clock::now() < give_up) {
    if (Clock::now() >= next_ask) {
      const blox7::Status asked =
          blox7::runtime::ExternalLaunchBroker::AskOwnerToMakeRoom(ask);
      if (asked.ok()) {
        give_up = std::min(Clock::now() + patience, latest);
      } else if (asked.code() != blox7::StatusCode::kUnavailable) {
        return false;
      }
      next_ask = Clock::now() + std::chrono::seconds(1);
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    *lock = blox7::runtime::SingleInstanceLock::AcquireForLaunch(environment,
                                                                 paths);
  }
  options->forwarding_timeout_ms = 1000;
  return lock->acquired();
}

void PromptFirstLaunchSignIn(
    const blox7::runtime::ProcessEnvironment& environment,
    const blox7::runtime::RuntimePaths& paths,
    blox7::services::AuthService& auth_service,
    const std::shared_ptr<blox7::services::HttpClient>& http_client,
    blox7::runtime::AuthRuntimeComposition* composition) {
  if (composition == nullptr ||
      composition->status != blox7::runtime::AuthRuntimeStatus::kGuest ||
      environment.Get("BLOX7_GUEST") == "1" ||
      environment.Get("BLOX7_SKIP_FIRST_LAUNCH_LOGIN") == "1") {
    return;
  }
  if (environment.Get("BLOX7_NATIVE_LOGIN") != "0") {
    std::cout << "  [auth] native sign-in selected; opening Roblox welcome screen\n";
    return;
  }

  const std::filesystem::path helper = blox7::runtime::WebViewHelperPath();
  std::error_code exists_error;
  if (helper.empty() || !std::filesystem::exists(helper, exists_error)) {
    return;
  }

  std::cout << "\n======================================================\n"
            << "  First-Time Setup: Roblox Sign-In\n"
            << "======================================================\n"
            << "  [auth] no saved session found; opening desktop sign-in window...\n"
            << "  [auth] tip: you can use Quick Log In (QR code) or username/password\n"
            << "  [auth] (close the sign-in window to play as guest)\n\n";

  struct FirstLaunchContext {
    std::mutex mutex;
    std::string captured_cookie;
    bool finished = false;
  };
  auto context = std::make_shared<FirstLaunchContext>();

  blox7::runtime::WebViewHelperExitObserver exit_observer;
  exit_observer.context = context;
  exit_observer.on_exit = [](void* ctx) {
    auto* c = static_cast<FirstLaunchContext*>(ctx);
    std::lock_guard<std::mutex> lock(c->mutex);
    c->finished = true;
  };

  const auto launched = blox7::runtime::LaunchWebViewHelper(
      helper, "https://www.roblox.com/login", exit_observer);
  if (!launched || launched.process == nullptr) {
    return;
  }
  if (!launched.process->WaitUntilReady(std::chrono::milliseconds(5000))) {
    std::cerr << "  [auth] sign-in window did not become ready\n";
    (void)launched.process->RequestClose();
    return;
  }
  (void)launched.process->SetRobloxCookie("");
  (void)launched.process->SetTitle("Roblox sign in");
  (void)launched.process->SetVisible(true);

  std::vector<blox7::runtime::WebViewHelperEvent> events;
  while (true) {
    {
      std::lock_guard<std::mutex> lock(context->mutex);
      if (context->finished) {
        break;
      }
    }
    if (launched.process->DrainEvents(&events)) {
      for (const auto& event : events) {
        if (event.type ==
            blox7::runtime::WebViewHelperEventType::kRobloxCookie) {
          std::lock_guard<std::mutex> lock(context->mutex);
          context->captured_cookie = event.payload;
          (void)launched.process->RequestClose();
          break;
        }
      }
      events.clear();
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(30));
  }

  if (!context->captured_cookie.empty()) {
    if (blox7::runtime::PersistRobloxCookie(paths.cookie_file(),
                                               context->captured_cookie)) {
      blox7::runtime::AuthRuntimeComposition new_comp =
          blox7::runtime::ComposeAuthRuntime(environment, paths,
                                                auth_service, http_client);
      if (new_comp.status ==
          blox7::runtime::AuthRuntimeStatus::kAuthenticated) {
        *composition = std::move(new_comp);
        std::cout << "  [auth] desktop sign-in successful; launching authenticated session\n";
      }
    }
  } else {
    std::cout << "  [auth] desktop sign-in window closed; continuing as guest\n";
  }
}

}  // namespace

int main(int argc, char* argv[]) {
  const auto process_started_at = std::chrono::system_clock::now();
  blox7::runtime::CommandLineParseResult command_line =
      blox7::runtime::ParseCommandLine(argc, argv);
  if (!command_line) {
    std::cerr << command_line.error << "\n\n"
              << blox7::runtime::CommandLineUsage(
                     command_line.options.program_name);
    return blox7::runtime::kBadArgumentsExit;
  }
  if (command_line.options.mode == blox7::runtime::CommandMode::kHelp) {
    std::cout << blox7::runtime::CommandLineUsage(
        command_line.options.program_name);
    return EXIT_SUCCESS;
  }
  std::string command_line_error;
  if (!blox7::runtime::ApplySupportedLaunchPolicy(&command_line_error)) {
    std::cerr << "[FATAL] " << command_line_error << '\n';
    return EXIT_FAILURE;
  }

  const blox7::runtime::ProcessEnvironment environment;
  const std::string built_in_compatibility_manifest = environment.GetOr(
      "BLOX7_UPDATE_COMPATIBILITY_PATH",
      environment.GetOr("BLOX7_COMPATIBILITY_MANIFEST",
                        BLOX7_DEFAULT_COMPATIBILITY_MANIFEST));
  const blox7::runtime::RuntimePaths paths =
      blox7::runtime::RuntimePaths::FromEnvironment(environment);
  std::optional<blox7::runtime::RobloxExperienceLaunchRequest>
      external_launch_request;
  if (!command_line.options.launch_request_json.empty()) {
    external_launch_request.emplace();
    const blox7::Status launch_status =
        blox7::runtime::ParseRobloxExperienceLaunchJson(
            command_line.options.launch_request_json,
            &*external_launch_request);
    if (!launch_status.ok()) {
      std::cerr << "[FATAL] Invalid controlled website launch request\n";
      return EXIT_FAILURE;
    }
  }
  SecretString website_ticket;
  website_ticket.value = std::move(command_line.options.website_ticket);
  SecretString deferred_link;
  if (command_line.options.website_link_needs_sign_in) {
    deferred_link.value = command_line.options.raw_launch_argument;
  }
  blox7::runtime::ScrubCommandLineLaunchArguments(&command_line.options,
                                                     argc, argv);
  blox7::runtime::SessionLog session_log;
  std::optional<blox7::runtime::SingleInstanceLock> instance_lock;
  ExternalLaunchBrokerScope external_launch_broker;
  blox7::runtime::ExternalLaunchBrokerOptions broker_options;
  const bool isolated_canary =
      environment.GetOr("BLOX7_ISOLATED_CANARY", "0") == "1";
  if (isolated_canary && command_line.options.website_link) {
    std::cerr << "[FATAL] Website launches are unavailable inside isolated "
                 "canary\n";
    return EXIT_FAILURE;
  }
  {
    instance_lock.emplace(
        blox7::runtime::SingleInstanceLock::AcquireForLaunch(environment,
                                                                paths));
    if (!isolated_canary && instance_lock->already_running() &&
        !website_ticket.value.empty() &&
        TakeOverWhenSignedOut(environment, paths, &broker_options,
                              &*instance_lock)) {
      std::cout << "  [launch] the open Blox7 was signed out, this one takes "
                   "over\n";
    }
    if (!instance_lock->acquired()) {
      if (!isolated_canary && instance_lock->already_running() &&
          external_launch_request.has_value()) {
        const blox7::Status forward_status =
            blox7::runtime::ExternalLaunchBroker::ForwardToOwner(
                broker_options, *external_launch_request);
        if (forward_status.ok()) {
          std::cout << "  [launch] sent website join to running Blox7\n";
          return EXIT_SUCCESS;
        }
        std::cerr << "[FATAL] Cannot send website join to running Blox7: "
                  << forward_status.message() << '\n';
      } else if (instance_lock->already_running() &&
                 command_line.options.website_link) {
        std::cout << "  [launch] Blox7 is already open\n";
        return EXIT_SUCCESS;
      } else if (instance_lock->already_running()) {
        std::cerr << "[FATAL] Blox7 is already running for this user\n";
      } else {
        std::cerr << "[FATAL] " << instance_lock->error() << '\n';
        return EXIT_FAILURE;
      }
      return blox7::runtime::kAlreadyRunningExit;
    }
  }
  const blox7::runtime::RuntimeConfigBootstrapResult config_bootstrap =
      blox7::runtime::EnsureRuntimeConfigFile(paths.config_file());
  if (!config_bootstrap) {
    std::cerr << "[FATAL] Cannot prepare " << paths.config_file() << ": "
              << config_bootstrap.error << '\n';
    return EXIT_FAILURE;
  }
  blox7::runtime::RuntimeConfigLoadResult runtime_config =
      blox7::runtime::LoadRuntimeConfig(environment, paths.config_file());
  if (!runtime_config) {
    std::cerr << "[FATAL] Cannot load " << paths.config_file() << ": "
              << runtime_config.error << '\n';
    return EXIT_FAILURE;
  }
  const std::vector<std::string> unknown_keys = runtime_config.unknown_keys;
  if (!blox7::runtime::ApplyGraphicsLaunchPolicy(runtime_config.config,
                                                 &command_line_error)) {
    std::cerr << "[FATAL] " << command_line_error << '\n';
    return EXIT_FAILURE;
  }
  std::future<blox7::graphics::VulkanDeviceCheck> vulkan_check;
  if (runtime_config.config.graphics_backend() ==
      blox7::runtime::GraphicsBackend::kVulkan) {
    vulkan_check =
        std::async(std::launch::async, &blox7::graphics::CheckVulkanDevice,
                   environment.Get("BLOX7_VULKAN_DEVICE").value_or(""));
  }
  const bool direct3d9 = runtime_config.config.graphics_backend() ==
                         blox7::runtime::GraphicsBackend::kDirect3D9;
  std::future<blox7::runtime::Direct3D9StartResult> direct3d9_start;
  blox7::runtime::MemoryLimitWatchdog memory_limit_watchdog;
  const bool use_memory_limit =
      runtime_config.config.performance().memory_limit_enabled();
  const std::uint64_t memory_limit_bytes =
      use_memory_limit
          ? runtime_config.config.performance().memory_limit_bytes()
          : 0;
  {
    session_log = blox7::runtime::SessionLog::Start(
        environment, paths, process_started_at);
    if (session_log) {
      std::cout << session_log.Header(
                       paths, runtime_config.config.graphics_backend_name())
                << std::flush;
    } else if (session_log.attempted()) {
      std::cerr << "  [session] automatic logging unavailable: "
                << session_log.error() << '\n';
    }
    blox7::runtime::LogProcessDiagnostics(
        blox7::runtime::ProcessDiagnosticStage::kStartup);
  }
  if (direct3d9) {
    const std::filesystem::path record =
        paths.state_root() /
        std::string(blox7::runtime::kDirect3D9FailureFile);
    const std::string gpu = environment.Get("BLOX7_VULKAN_DEVICE").value_or("");
    blox7::runtime::ConfigureDirect3D9Failure(record, gpu);
    direct3d9_start = std::async(
        std::launch::async, &blox7::runtime::StartDirect3D9, record, gpu,
        environment.Get("BLOX7_D3D9_TEST_REFUSE").value_or(""));
  }
  if (!isolated_canary) blox7::runtime::AddWindowsRoots();
  if (runtime_config.config.fleasion_enabled()) {
    const auto fleasion = blox7::runtime::PrepareFleasion(
        runtime_config.config, environment, paths);
    if (!fleasion ||
        setenv("BLOX7_CA_BUNDLE", fleasion.bundle.c_str(), 1) != 0 ||
        setenv("BLOX7_FLEASION_BASE_CA_BUNDLE", fleasion.base_bundle.c_str(), 1) != 0 ||
        setenv("BLOX7_FLEASION_GENERATED_BUNDLE", fleasion.bundle.c_str(), 1) != 0 ||
        setenv("BLOX7_FLEASION_CA_CERTIFICATE", fleasion.certificate.c_str(), 1) != 0) {
      std::cerr << "[FATAL] Cannot prepare Fleasion: "
                << (!fleasion ? fleasion.error : "cannot export certificate paths") << '\n';
      return EXIT_FAILURE;
    }
    if (const auto& proxy = runtime_config.config.network_proxy(); proxy &&
        (setenv("BLOX7_HTTP_PROXY_HOST", proxy->host.c_str(), 1) != 0 ||
         setenv("BLOX7_HTTP_PROXY_PORT", std::to_string(proxy->port).c_str(), 1) != 0 ||
         setenv("BLOX7_HTTP_PROXY_SCHEME", proxy->scheme.c_str(), 1) != 0)) {
      std::cerr << "[FATAL] Cannot export Fleasion proxy\n";
      return EXIT_FAILURE;
    }
    runtime_config = blox7::runtime::LoadRuntimeConfig(environment, paths.config_file());
    if (!runtime_config) {
      std::cerr << "[FATAL] Cannot apply Fleasion: " << runtime_config.error << '\n';
      return EXIT_FAILURE;
    }
    std::cout << "  [fleasion] mode=" << runtime_config.config.fleasion_proxy_mode()
              << " certificate=" << fleasion.certificate
              << " trust_bundle=" << fleasion.bundle << '\n';
    if (runtime_config.config.network_proxy()) {
      std::cout << "  [fleasion] proxy=" << blox7::runtime::BuildNetworkProxyUrl(
          *runtime_config.config.network_proxy()) << "; start Fleasion before Roblox\n";
    }
  }
  if (!blox7::runtime::ExportNetworkProxyEnvironment(
          runtime_config.config, &command_line_error)) {
    std::cerr << "[FATAL] " << command_line_error << '\n';
    return EXIT_FAILURE;
  }
  if (const auto& ca_bundle = runtime_config.config.ca_bundle();
      ca_bundle.has_value() && runtime_config.config.ca_bundle_valid() &&
      setenv("BLOX7_CA_BUNDLE", ca_bundle->c_str(), 0) != 0) {
    std::cerr << "[FATAL] Cannot apply the CA bundle\n";
    return EXIT_FAILURE;
  }
  const std::optional<blox7::runtime::CheckedRobloxSession> website_session =
      SignInFromWebsite(paths, &website_ticket.value,
                        command_line.options.website_launch_time_ms);
  if (!deferred_link.value.empty()) {
    blox7::runtime::RobloxLaunchLink link;
    const blox7::Status link_status =
        blox7::runtime::ParseRobloxLaunchLink(deferred_link.value, &link);
    WipeString(&link.auth_ticket);
    WipeString(&deferred_link.value);
    if (!link_status.ok() || !link.request.has_value()) {
      std::cerr << "[FATAL] Cannot find the game to join\n";
      return EXIT_FAILURE;
    }
    external_launch_request = std::move(*link.request);
  }
  for (const std::string& key : unknown_keys) {
    std::cerr << "  [runtime] config.yaml: " << key
              << " is not a setting of this Blox7, skipped\n";
  }
  if (!config_bootstrap.damaged.empty()) {
    std::cerr << "  [runtime] " << paths.config_file()
              << " was damaged, Blox7 starts with its default settings. It is "
                 "kept as "
              << config_bootstrap.damaged << '\n';
  } else if (config_bootstrap.created()) {
    std::cout << "  [runtime] created first-run configuration: "
              << paths.config_file() << '\n';
  }
  if (config_bootstrap.cleaned()) {
    std::cout << "  [runtime] removed settings Blox7 no longer has from "
              << paths.config_file() << '\n';
  }
  const blox7::graphics::VulkanDeviceCheck vulkan =
      vulkan_check.valid()
          ? vulkan_check.get()
          : blox7::graphics::VulkanDeviceCheck{true, 0, ""};
  std::cerr << vulkan.log;
  const bool reshade_loaded = vulkan.reshade_api_version != 0;
  if (!vulkan.found) {
    std::cout << "  [runtime] Roblox finds no Vulkan device to draw with "
                 "here, running OpenGL ES instead\n";
    if (setenv("BLOX7_GRAPHICS_BACKEND", "opengl", 1) != 0) {
      std::cerr << "[FATAL] Cannot switch the graphics backend\n";
      return EXIT_FAILURE;
    }
    runtime_config =
        blox7::runtime::LoadRuntimeConfig(environment, paths.config_file());
    if (!runtime_config) {
      std::cerr << "[FATAL] " << runtime_config.error << '\n';
      return EXIT_FAILURE;
    }
    if (!blox7::runtime::ApplyGraphicsLaunchPolicy(runtime_config.config,
                                                   &command_line_error)) {
      std::cerr << "[FATAL] " << command_line_error << '\n';
      return EXIT_FAILURE;
    }
  }
  std::cout << "  [runtime] graphics backend="
            << runtime_config.config.graphics_backend_name()
            << (runtime_config.config.graphics_backend() ==
                        blox7::runtime::GraphicsBackend::kSystem
                    ? " (EGL/OpenGL ES)"
                    : "")
            << '\n';
  if ((reshade_loaded
           ? setenv("BLOX7_RESHADE",
                    std::to_string(vulkan.reshade_api_version).c_str(), 1)
           : unsetenv("BLOX7_RESHADE")) != 0) {
    std::cerr << "[FATAL] Cannot export the ReShade state\n";
    return EXIT_FAILURE;
  }

  if (use_memory_limit) {
    if (!memory_limit_watchdog.Start(memory_limit_bytes, &command_line_error)) {
      std::cerr << "[FATAL] " << command_line_error << '\n';
      return EXIT_FAILURE;
    }
    std::cout << "  [memory] RSS+swap watchdog active at "
              << runtime_config.config.performance().memory_limit_mb
              << " MiB\n";
  }
  const bool uses_managed_payload =
      !environment.HasNonEmpty("ROBLOX_LIB_PATH") &&
      runtime_config.config.roblox_library_path() ==
          std::filesystem::path("rbx_bin/libroblox.so");
  if (!uses_managed_payload &&
      !environment.HasNonEmpty("BLOX7_ASSET_PATH")) {
    const std::filesystem::path adjacent_assets =
        blox7::runtime::ResolveAdjacentRobloxAssetPath(
            runtime_config.config.roblox_library_path(),
            paths.working_directory());
    if (adjacent_assets.empty() ||
        setenv("BLOX7_ASSET_PATH", adjacent_assets.c_str(), 1) != 0) {
      std::cerr << "[FATAL] Cannot bind assets to explicit Roblox library\n";
      return EXIT_FAILURE;
    }
    std::cout << "  [runtime] explicit Roblox library uses adjacent assets: "
              << adjacent_assets << '\n';
  }
  if (direct3d9_start.valid()) {
    const blox7::runtime::Direct3D9StartResult started =
        direct3d9_start.get();
    std::cerr << started.log << std::flush;
    if (!started.ok) {
      blox7::runtime::EndDirect3D9(
          started.kind, started.reason,
          started.record.empty() ? std::string() : "log:\n" + started.record);
    }
    blox7::runtime::StartDirect3D9LogDrain();
    blox7::window::SetDirect3D9QuitHook(&blox7::runtime::QuitDirect3D9);
  }
  blox7::runtime::BackgroundPayloadUpdate background_update;
  if (uses_managed_payload) {
    if (setenv("BLOX7_GRAPHICS_BACKEND",
               runtime_config.config.graphics_backend_name().c_str(), 1) != 0) {
      std::cerr << "[FATAL] Cannot configure the Roblox update graphics backend\n";
      return EXIT_FAILURE;
    }
    const blox7::runtime::PayloadUpdatePreflightResult update_preflight =
        blox7::runtime::RunPayloadUpdatePreflight(environment, paths);
    if (direct3d9 && update_preflight.renderer_rejected) {
      blox7::runtime::EndDirect3D9(
          "build", update_preflight.details,
          blox7::runtime::Direct3D9FailureDetail());
    }
    if (!update_preflight) {
      std::cerr << "[FATAL] " << update_preflight.error;
      if (!update_preflight.details.empty()) {
        std::cerr << ": " << update_preflight.details;
      }
      std::cerr << '\n';
      return EXIT_FAILURE;
    }
    background_update.Start(environment, paths);
  }
  if (!blox7::runtime::ExportRuntimePathEnvironment(paths,
                                                       &command_line_error)) {
    std::cerr << "[FATAL] " << command_line_error << '\n';
    return EXIT_FAILURE;
  }
  {
    const blox7::Status window_state_status =
        blox7::window::ConfigureWindowStatePersistence(paths.state_root() /
                                                          "window-state.json");
    if (!window_state_status.ok()) {
      std::cerr << "[FATAL] Cannot configure window state persistence: "
                << window_state_status.message() << '\n';
      return EXIT_FAILURE;
    }
  }
  std::filesystem::path app_storage_file;
  {
    const blox7::runtime::InputCapabilityConfig& input =
        runtime_config.config.input_capabilities();
    const std::string platform_profile =
        blox7::runtime::BuildPlatformProfileRevision(
            runtime_config.config.device_profile().cache_key,
            input.touch_enabled, input.mouse_enabled, input.keyboard_enabled);
    const blox7::runtime::PlatformCacheMigrationResult cache_migration =
        blox7::runtime::MigratePlatformProfileCaches(
            environment, paths, platform_profile,
            input.keyboard_enabled && input.mouse_enabled &&
                !input.touch_enabled);
    if (!cache_migration) {
      std::cerr << "[FATAL] Platform cache migration failed: "
                << cache_migration.error << '\n';
      return EXIT_FAILURE;
    }
    app_storage_file = cache_migration.app_storage_file;
    setenv("BLOX7_APP_STORAGE_FILE_INTERNAL", app_storage_file.c_str(), 1);
    if (!cache_migration.app_storage_kept.empty()) {
      std::cerr << "  [runtime] Roblox's app storage was unreadable, it is "
                   "kept as "
                << cache_migration.app_storage_kept
                << " and Roblox starts with fresh app storage\n";
    }
    if (cache_migration.transitioned) {
      std::cout << "  [runtime] platform cache profile transitioned; "
                << "refreshable identity and policy caches invalidated="
                << (cache_migration.app_storage_updated ? 1 : 0) << '\n';
    }
    if (!cache_migration.input_error.empty()) {
      std::cerr << "  [input] Roblox's saved input mode unchanged: "
                << cache_migration.input_error << '\n';
    } else if (cache_migration.keyboard_and_mouse_remembered) {
      std::cout << "  [input] Roblox starts on keyboard and mouse\n";
    }
  }
  const bool needs_active_library =
      !environment.HasNonEmpty("ROBLOX_LIB_PATH") &&
      runtime_config.config.roblox_library_path() ==
          std::filesystem::path("rbx_bin/libroblox.so");
  const bool needs_active_assets =
      !environment.HasNonEmpty("BLOX7_ASSET_PATH");
  if (needs_active_library || needs_active_assets) {
    const blox7::runtime::ActivePayloadPaths active =
        paths.ResolveActivePayload();
    if (!active) {
      std::cerr << "[FATAL] Cannot resolve " << paths.active_payload_manifest()
                << ": " << active.error << '\n';
      return EXIT_FAILURE;
    }
    if (active.active) {
      if (uses_managed_payload &&
          !blox7::runtime::PrepareManagedPayloadWorkingDirectory(
              paths, active, &command_line_error)) {
        std::cerr << "[FATAL] " << command_line_error << '\n';
        return EXIT_FAILURE;
      }
      {
        std::ifstream manifest(active.root / "roblox_payload.json");
        const std::string text((std::istreambuf_iterator<char>(manifest)),
                               std::istreambuf_iterator<char>());
        const std::size_t key = text.find("\"version_name\"");
        const std::size_t open =
            key == std::string::npos ? key : text.find('"', text.find(':', key) + 1);
        const std::size_t close =
            open == std::string::npos ? open : text.find('"', open + 1);
        if (close != std::string::npos && close > open + 1)
          setenv("BLOX7_ROBLOX_VERSION",
                 text.substr(open + 1, close - open - 1).c_str(), 1);
      }
      if ((needs_active_library &&
           setenv("ROBLOX_LIB_PATH", active.roblox_library.c_str(), 1) != 0) ||
          (needs_active_assets &&
           setenv("BLOX7_ASSET_PATH", active.assets_content.c_str(), 1) !=
               0)) {
        std::cerr << "[FATAL] Cannot activate resolved Roblox payload\n";
        return EXIT_FAILURE;
      }
      if (uses_managed_payload) {
        bool use_external_profile = !active.compatibility_manifest.empty();
        if (use_external_profile) {
          const blox7::compat::BuildIdResult active_build_id =
              blox7::compat::ReadElfBuildId(active.roblox_library.string());
          if (!active_build_id) {
            std::cerr << "[FATAL] Cannot identify active Roblox payload: "
                      << active_build_id.error << '\n';
            return EXIT_FAILURE;
          }
          use_external_profile = blox7::compat::FindHostAbiProfile(
                                     active_build_id.build_id) == nullptr;
        }
        if (use_external_profile) {
          if (setenv("BLOX7_COMPATIBILITY_MANIFEST",
                     active.compatibility_manifest.c_str(), 1) != 0 ||
              setenv("BLOX7_HOST_ABI_PROFILE_FILE",
                     active.host_abi_profile.c_str(), 1) != 0 ||
              setenv("BLOX7_HOST_ABI_APPROVAL_RECEIPT",
                     active.host_abi_approval_receipt.c_str(), 1) != 0 ||
              setenv("BLOX7_HOST_ABI_PAYLOAD_STAMP",
                     active.payload_stamp.c_str(), 1) != 0) {
            std::cerr
                << "[FATAL] Cannot activate approved Roblox ABI profile\n";
            return EXIT_FAILURE;
          }
        } else if (setenv("BLOX7_COMPATIBILITY_MANIFEST",
                          built_in_compatibility_manifest.c_str(), 1) != 0 ||
                   unsetenv("BLOX7_HOST_ABI_PROFILE_FILE") != 0 ||
                   unsetenv("BLOX7_HOST_ABI_APPROVAL_RECEIPT") != 0 ||
                   unsetenv("BLOX7_HOST_ABI_PAYLOAD_STAMP") != 0) {
          std::cerr << "[FATAL] Cannot activate built-in Roblox ABI profile\n";
          return EXIT_FAILURE;
        }
      }
      runtime_config = blox7::runtime::LoadRuntimeConfig(
          environment, paths.config_file());
      if (!runtime_config) {
        std::cerr << "[FATAL] Cannot resolve runtime configuration: "
                  << runtime_config.error << '\n';
        return EXIT_FAILURE;
      }
    }
  }
  if (!blox7::runtime::ExportRuntimeConfigEnvironment(runtime_config.config,
                                                         &command_line_error)) {
    std::cerr << command_line_error << '\n';
    return EXIT_FAILURE;
  }
  if (const char* user_agent = std::getenv("BLOX7_USER_AGENT");
      user_agent != nullptr &&
      std::string_view(user_agent).find(
          blox7::runtime::kRobloxVersionPlaceholder) != std::string_view::npos) {
    const std::string version = blox7::runtime::ActiveRobloxVersion();
    if (version.empty()) unsetenv("BLOX7_USER_AGENT");
    else setenv("BLOX7_USER_AGENT",
                blox7::runtime::FillRobloxVersion(user_agent, version).c_str(), 1);
  }
  if (const char* user_agent = std::getenv("BLOX7_USER_AGENT")) {
    const blox7::runtime::DeviceMemoryProfile memory =
        blox7::runtime::DetectDeviceMemoryProfile();
    if (memory.low_ram_device) {
      setenv("BLOX7_USER_AGENT",
             blox7::runtime::WithDeviceMemory(user_agent, memory.total_memory_mb)
                 .c_str(),
             1);
    }
  }
  if (!environment.HasNonEmpty("BLOX7_NATIVE_SET_DEFAULT_POLICY_FILE") &&
      setenv("BLOX7_NATIVE_SET_DEFAULT_POLICY_FILE", "1", 1) != 0) {
    std::cerr << "[FATAL] Cannot enable Roblox default app-policy file\n";
    return EXIT_FAILURE;
  }
  {
    std::cout << "  [runtime] device profile="
              << runtime_config.config.device_profile().name << " class="
              << blox7::runtime::DeviceClassName(
                     runtime_config.config.device_profile().device_class)
              << " model=\""
              << runtime_config.config.device_profile().display_name
              << "\" touch="
              << runtime_config.config.input_capabilities().touch_enabled
              << " mouse="
              << runtime_config.config.input_capabilities().mouse_enabled
              << " keyboard="
              << runtime_config.config.input_capabilities().keyboard_enabled
              << '\n';
    if (const char* user_agent = std::getenv("BLOX7_USER_AGENT")) {
      std::cout << "  [runtime] user agent=" << user_agent << '\n';
    }
  }
  {
    const std::filesystem::path fflags_path =
        paths.config_root() / "fflags.json";
    const auto fflags = blox7::services::LoadAndMergeFflagsFile(
        fflags_path,
        environment.GetOr("BLOX7_CLIENT_SETTINGS_OVERRIDES_JSON", "{}"));
    if (!fflags.error.empty()) {
      std::cerr << "[FATAL] Cannot load FFlag overrides from " << fflags_path
                << ": " << fflags.error << '\n';
      return EXIT_FAILURE;
    }
    if (fflags.damaged) {
      std::cerr << "  [runtime] " << fflags_path
                << " was damaged, starting without FFlag overrides\n";
    }
    if (fflags.loaded) {
      std::cout << "  [runtime] loaded " << fflags.count
                << " FFlag overrides from " << fflags_path << '\n';
    }
    blox7::runtime::FrameRatePolicy frame_rate =
        runtime_config.config.frame_rate();
    const std::optional<int> roblox_cap =
        blox7::runtime::RobloxFramerateCapFor(frame_rate);
    std::string frame_rate_error;
    const std::filesystem::path app_data =
        paths.android_data_root() / "files" / "appData";
    if (blox7::runtime::SyncRobloxFramerateCap(
            app_data, paths.state_root() / "roblox-framerate-cap", roblox_cap,
            &frame_rate_error)) {
      frame_rate.held_by_roblox_setting = roblox_cap.has_value();
    } else {
      std::cerr << "  [runtime] Roblox frame-rate setting unchanged: "
                << frame_rate_error << '\n';
    }
    const int saved_roblox_cap =
        blox7::runtime::ReadRobloxFramerateCap(app_data).value_or(0);
    frame_rate.roblox_cap = saved_roblox_cap;
    if (saved_roblox_cap > 0) {
      setenv("BLOX7_ROBLOX_FRAMERATE_CAP",
             std::to_string(saved_roblox_cap).c_str(), 1);
    } else {
      unsetenv("BLOX7_ROBLOX_FRAMERATE_CAP");
    }
    frame_rate.cap_above_scheduler =
        frame_rate.held_by_roblox_setting ||
        saved_roblox_cap > blox7::runtime::kMaximumSupportedRobloxSchedulerFps;
    if (frame_rate.cap_above_scheduler) {
      std::cout << "  [runtime] dynamic resolution follows Roblox's frame-time "
                   "target, not the frame cap\n";
    }
    if (frame_rate.held_by_roblox_setting) {
      std::cout << "  [runtime] frame-rate cap=" << *roblox_cap
                << " via Roblox FramerateCap vsync="
                << runtime_config.config.vsync_mode() << '\n';
    } else if (frame_rate.mode ==
               blox7::runtime::FrameRateLimitMode::kUnlimited) {
      std::cout << "  [runtime] frame-rate mode=unlimited scheduler_target="
                << blox7::runtime::kMaximumSupportedRobloxSchedulerFps
                << " vsync=" << runtime_config.config.vsync_mode() << '\n';
    }
    std::string own_overrides = fflags.json;
    if (direct3d9 &&
        !blox7::runtime::MergeTextureMemoryClientSettingsOverrides(
            blox7::runtime::Direct3D9TexturesNow().card, fflags.json,
            &own_overrides, &command_line_error)) {
      std::cerr << "[FATAL] Cannot apply the Direct3D 9 memory policy: "
                << command_line_error << '\n';
      return EXIT_FAILURE;
    }
    std::string client_settings_overrides;
    if (!blox7::runtime::MergeRuntimeClientSettingsOverrides(
            frame_rate, runtime_config.config.performance(), own_overrides,
            &client_settings_overrides, &command_line_error)) {
      std::cerr << "[FATAL] Cannot apply runtime client-settings policy: "
                << command_line_error << '\n';
      return EXIT_FAILURE;
    }
    const blox7::runtime::AvxState avx = blox7::runtime::DetectAvxState();
    std::string luau_codegen_overrides;
    if (!blox7::runtime::MergeLuauCodegenClientSettingsOverrides(
            avx, client_settings_overrides, &luau_codegen_overrides,
            &command_line_error)) {
      std::cerr << "[FATAL] Cannot apply Luau codegen policy: "
                << command_line_error << '\n';
      return EXIT_FAILURE;
    }
    if (avx.luau_codegen_off()) {
      std::cout << "  [runtime] luau native code off: cpu has avx, windows "
                   "has avx state off (osxsave="
                << avx.osxsave << " xcr0=0x" << std::hex << avx.xcr0
                << std::dec << ")\n";
    }
    std::string reshade_overrides;
    bool reshade_full_resolution = false;
    if (!blox7::runtime::MergeReShadeClientSettingsOverrides(
            reshade_loaded, luau_codegen_overrides, &reshade_overrides,
            &reshade_full_resolution, &command_line_error)) {
      std::cerr << "[FATAL] Cannot apply ReShade policy: "
                << command_line_error << '\n';
      return EXIT_FAILURE;
    }
    if (reshade_loaded) {
      std::cout << (reshade_full_resolution
                        ? "  [runtime] ReShade is loaded: the 3D renders at "
                          "full resolution so its depth effects line up\n"
                        : "  [runtime] ReShade is loaded: the 3D keeps the "
                          "picked resolution\n");
    }
    std::string game_cache_overrides;
    if (!blox7::runtime::MergeGameCacheClientSettingsOverrides(
            GameCacheLimitMb(paths), reshade_overrides, &game_cache_overrides,
            &command_line_error)) {
      std::cerr << "[FATAL] Cannot apply game cache policy: "
                << command_line_error << '\n';
      return EXIT_FAILURE;
    }
    std::string renderer_overrides = game_cache_overrides;
    if (direct3d9) {
      std::uint32_t pinned = 0;
      std::uint32_t replaced = 0;
      if (!blox7::runtime::MergeDirect3D9ClientSettingsOverrides(
              game_cache_overrides, &renderer_overrides, &pinned, &replaced,
              &command_line_error)) {
        std::cerr << "[FATAL] Cannot apply the Direct3D 9 pins: "
                  << command_line_error << '\n';
        return EXIT_FAILURE;
      }
      std::cout << "  [d3d9] " << pinned
                << " client settings pinned for Direct3D 9";
      if (replaced != 0) {
        std::cout << ", " << replaced << " of them over your own";
      }
      std::cout << '\n';
    }
    if (setenv("BLOX7_CLIENT_SETTINGS_OVERRIDES_JSON",
               renderer_overrides.c_str(), 1) != 0) {
      std::cerr << "[FATAL] Cannot export runtime client-settings policy\n";
      return EXIT_FAILURE;
    }
    std::cout << "  [runtime] Roblox crash-report uploads disabled by "
                 "mandatory policy\n";
    const auto physics_worker_mode =
        runtime_config.config.performance().physics_worker_mode;
    const int physical_core_count =
        runtime_config.config.performance().physical_core_count;
    const int engine_worker_count = std::max(1, physical_core_count);
    if (physics_worker_mode == blox7::runtime::PhysicsWorkerMode::kLatency) {
      std::cout << "  [runtime] physics worker mode=latency: Roblox-managed "
                   "worker pools, midphase batch=128\n";
    } else if (physics_worker_mode ==
               blox7::runtime::PhysicsWorkerMode::kThroughput) {
      std::cout << "  [runtime] physics worker mode=throughput: midphase "
                   "batch=128\n";
    }
    if ((runtime_config.config.performance().multithreaded_rendering ||
         physics_worker_mode ==
             blox7::runtime::PhysicsWorkerMode::kThroughput) &&
        physics_worker_mode != blox7::runtime::PhysicsWorkerMode::kLatency) {
      std::cout << "  [runtime] full multithreaded engine queues enabled: "
                << engine_worker_count << " cluster tasks, "
                << std::max(1, engine_worker_count / 2)
                << " occlusion workers\n";
    } else if (runtime_config.config.performance().multithreaded_rendering &&
               physics_worker_mode ==
                   blox7::runtime::PhysicsWorkerMode::kLatency) {
      std::cout << "  [runtime] latency mode leaves scheduler/render worker "
                   "counts under Roblox client-settings control\n";
    }
  }
  const libc_shim::HostCaBundleResolution ca_bundle =
      libc_shim::ResolveHostCaBundle();
  if (ca_bundle.status == libc_shim::HostCaBundleStatus::kInvalidOverride) {
    std::cerr << "Invalid BLOX7_CA_BUNDLE: expected a readable, non-empty "
                 "absolute regular file\n";
    return 2;
  }
  blox7::legacy::PrefetchClientSettings();
  auto http_client = std::make_shared<blox7::services::CurlHttpClient>();
  blox7::services::AuthService auth_service(*http_client);
  std::future<blox7::runtime::AuthRuntimeComposition> composing =
      std::async(std::launch::async, [&] {
        return blox7::runtime::ComposeAuthRuntime(
            environment, paths, auth_service, http_client, nullptr,
            website_session ? &*website_session : nullptr);
      });
  const auto fail_while_signing_in = [&] {
    background_update.Stop();
    session_log.Exit(EXIT_FAILURE);
  };

  blox7_android_log_add_observer(
      direct3d9 ? &WatchDirect3D9Start
      : runtime_config.config.graphics_backend() ==
              blox7::runtime::GraphicsBackend::kVulkan
          ? &WatchRendererStart<true>
          : &WatchRendererStart<false>);
  blox7::runtime::RobloxFullscreenRuntimeBridge fullscreen_bridge;
  blox7::audio::RobloxOutputDeviceBridge output_device_bridge;
  {
    const std::string compatibility_manifest =
        environment.GetOr("BLOX7_COMPATIBILITY_MANIFEST",
                          BLOX7_DEFAULT_COMPATIBILITY_MANIFEST);
    const blox7::compat::PayloadCompatibilityResult compatibility =
        blox7::compat::CheckPayloadCompatibility(
            runtime_config.config.roblox_library_path().string(),
            compatibility_manifest,
            command_line.options.allow_unverified_build);
    if (!compatibility) {
      std::cerr << "[FATAL] " << compatibility.error << '\n';
      fail_while_signing_in();
    }
    const blox7::Status fullscreen_status =
        fullscreen_bridge.Install(compatibility.profile);
    if (!fullscreen_status.ok()) {
      std::cerr << "[FATAL] Cannot install fullscreen runtime bridge: "
                << fullscreen_status.message() << '\n';
      fail_while_signing_in();
    }
    const blox7::Status output_device_status =
        output_device_bridge.Install(compatibility.profile);
    if (!output_device_status.ok()) {
      std::cerr << "[FATAL] Cannot install Roblox output-device bridge: "
                << output_device_status.message() << '\n';
      fail_while_signing_in();
    }
  }

  blox7::legacy::RuntimeDependencies dependencies;
  {
    blox7::services::BrowserTrackerService browser_tracker(*http_client);
    const blox7::services::BrowserTrackerResult browser_tracker_result =
        browser_tracker.EnsureInitialized(
            app_storage_file, paths.data_root() / "browser_tracker.cookie");
    if (!browser_tracker_result) {
      std::cerr << "  [runtime] BrowserTracker bootstrap skipped: "
                << browser_tracker_result.error;
      if (browser_tracker_result.http_status != 0) {
        std::cerr << " (HTTP " << browser_tracker_result.http_status << ')';
      }
      std::cerr << '\n';
    } else {
      std::cout << "  [runtime] BrowserTracker identity "
                << (browser_tracker_result.status ==
                            blox7::services::BrowserTrackerStatus::kCreated
                        ? "initialized"
                        : "loaded")
                << " before engine startup\n";
    }
    blox7::runtime::AuthRuntimeComposition composition = composing.get();
    if (!external_launch_request.has_value()) {
      PromptFirstLaunchSignIn(environment, paths, auth_service, http_client,
                              &composition);
    }
    if (!composition) {
      std::cerr << "[FATAL] Typed Roblox authentication preflight failed: "
                << composition.error;
      if (composition.http_status != 0) {
        std::cerr << " (HTTP " << composition.http_status << ')';
      }
      std::cerr << '\n';
      return EXIT_FAILURE;
    }
    composition.jni_vm->SetPlatformIdentity(jnivm::PlatformIdentity{
        runtime_config.config.input_capabilities().touch_enabled,
        runtime_config.config.input_capabilities().mouse_enabled,
        runtime_config.config.input_capabilities().keyboard_enabled,
        runtime_config.config.device_profile().pc_hardware,
        std::string(runtime_config.config.device_profile().platform_name),
        std::string(runtime_config.config.device_profile().display_name),
        std::string(runtime_config.config.device_profile().manufacturer),
        std::string(runtime_config.config.device_profile().model),
        std::string(runtime_config.config.device_profile().brand),
        std::string(runtime_config.config.device_profile().device_code),
        std::string(runtime_config.config.device_profile().device_sku),
        std::string(runtime_config.config.device_profile().soc_model),
    });
    if (composition.rejected_credential_retired) {
      std::cout << "  [auth] saved Roblox session expired; continuing with "
                   "native sign-in\n";
    }
    if (composition.status ==
        blox7::runtime::AuthRuntimeStatus::kAuthenticated) {
      if (setenv("BLOX7_NATIVE_SET_USER_ID", "1", 1) != 0) {
        std::cerr << "[FATAL] Cannot enable authenticated NativeSettings "
                     "identity\n";
        return EXIT_FAILURE;
      }
      std::cout
          << "  [auth] typed Roblox identity resolved for production VM\n";
    } else {
      std::cout
          << "  [auth] explicit guest identity selected for production VM\n";
    }
    if (composition.status ==
        blox7::runtime::AuthRuntimeStatus::kAuthenticated) {
      std::string forget_error;
      if (!blox7::runtime::ForgetOtherRobloxAccount(
              app_storage_file, composition.account_identity.user_id,
              &forget_error)) {
        std::cerr << "  [auth] the previous account's cached data couldn't "
                     "be cleared: "
                  << forget_error << '\n';
      }
    }
    if (runtime_config.config.desktop_playability()) {
      std::filesystem::path assets = paths.DefaultAssetPath();
      if (environment.HasNonEmpty("BLOX7_ASSET_PATH")) {
        assets = environment.GetOr("BLOX7_ASSET_PATH", "");
      }
      const std::filesystem::path default_app_policy =
          assets / "guac/defaultConfigs/GuacDefaultPolicy-GlobalDist.json";
      const std::int64_t app_policy_user_id =
          composition.status ==
                  blox7::runtime::AuthRuntimeStatus::kAuthenticated
              ? composition.account_identity.user_id
              : -1;
      const blox7::runtime::DesktopAppPolicyResult desktop_policy =
          blox7::runtime::ApplyDesktopAppPolicy(
              app_storage_file, default_app_policy, app_policy_user_id,
              runtime_config.config.theme_mode());
      if (desktop_policy.policy_json.empty()) {
        std::cerr << "[FATAL] Desktop Roblox app-policy failed: "
                  << desktop_policy.error << '\n';
        return EXIT_FAILURE;
      }
      if (!desktop_policy.dropped.empty()) {
        std::cerr << "  [runtime] Roblox's " << desktop_policy.dropped
                  << " can't be read, the desktop app-policy starts without "
                     "it\n";
      }
      if (!desktop_policy) {
        std::cerr << "  [runtime] the desktop app-policy only lasts for this "
                     "session: "
                  << desktop_policy.error << '\n';
      }
      std::string desktop_client_settings;
      if (!blox7::runtime::MergeDesktopAppPolicyClientSettingsOverride(
              desktop_policy.policy_json,
              environment.GetOr("BLOX7_CLIENT_SETTINGS_OVERRIDES_JSON",
                                "{}"),
              &desktop_client_settings, &command_line_error)) {
        std::cerr << "[FATAL] Cannot activate desktop Roblox app-policy: "
                  << command_line_error << '\n';
        return EXIT_FAILURE;
      }
      if (setenv("BLOX7_CLIENT_SETTINGS_OVERRIDES_JSON",
                 desktop_client_settings.c_str(), 1) != 0) {
        std::cerr << "[FATAL] Cannot export desktop Roblox app-policy\n";
        return EXIT_FAILURE;
      }
      std::cout << "  [runtime] desktop app-policy ready: normalized="
                << desktop_policy.normalized_policy_count
                << " updated=" << (desktop_policy.updated ? 1 : 0)
                << " runtime_override=1\n";
    }
    auto android_window_context =
        std::make_shared<AndroidWindowBridgeContext>();
    jnivm::AndroidWindowCallbacks android_window_callbacks;
    android_window_callbacks.set_flags = &QueueAndroidWindowFlags;
    composition.jni_vm->SetAndroidWindowCallbacks(
        std::move(android_window_context), android_window_callbacks);
    const blox7::Status audio_status =
        blox7::audio::InstallFmodJniAudioBridge(composition.jni_vm.get());
    if (!audio_status.ok()) {
      std::cerr << "[FATAL] Typed FMOD Java audio composition failed: "
                << audio_status.message() << '\n';
      return EXIT_FAILURE;
    }
    const blox7::Status voice_status =
        blox7::audio::InstallWebRtcJniAudioBridge(
            composition.jni_vm.get());
    if (!voice_status.ok()) {
      (void)blox7::audio::ShutdownFmodJniAudioBridge(
          composition.jni_vm.get());
      std::cerr << "[FATAL] WebRTC voice audio composition failed: "
                << voice_status.message() << '\n';
      return EXIT_FAILURE;
    }
    blox7::runtime::NoteOwnerSignedIn(
        composition.status ==
        blox7::runtime::AuthRuntimeStatus::kAuthenticated);
    dependencies = blox7::legacy::RuntimeDependencies(
        std::move(composition), &ShutdownPlatformBridges);
    dependencies.set_browser_tracker_cookie(
        browser_tracker_result.tracker_cookie);
  }
  if (!isolated_canary) {
    blox7::Status broker_status =
        blox7::runtime::ExternalLaunchBroker::StartOwnerAfterLockAcquired(
            broker_options, &external_launch_broker.broker(),
            external_launch_request.has_value() ? &*external_launch_request
                                                : nullptr);
    if (broker_status.ok()) external_launch_request.reset();
    if (broker_status.ok()) {
      broker_status = blox7::runtime::InstallActiveExternalLaunchBroker(
          external_launch_broker.broker());
    }
    if (!broker_status.ok()) {
      std::cerr << "[FATAL] Cannot activate website launch bridge: "
                << broker_status.message() << '\n';
      return EXIT_FAILURE;
    }
  }
  blox7::runtime::LogProcessDiagnostics(
      blox7::runtime::ProcessDiagnosticStage::kNativeRuntime);
  int runtime_status =
      blox7::legacy::Run(command_line.options, std::move(dependencies));
  blox7::runtime::DrainDirect3D9Log();
  __w32_perf_finish();
  background_update.Stop();
  blox7::runtime::LogProcessDiagnostics(
      blox7::runtime::ProcessDiagnosticStage::kShutdown);
  std::cerr << "[diagnostic] native runtime exit_status=" << runtime_status
            << '\n';
  const blox7::Status launch_broker_shutdown_status =
      external_launch_broker.Shutdown();
  if (!launch_broker_shutdown_status.ok()) {
    std::cerr << "  [launch] website bridge shutdown failed: "
              << launch_broker_shutdown_status.message() << '\n';
    runtime_status = EXIT_FAILURE;
  }
  output_device_bridge.Shutdown();
  fullscreen_bridge.Shutdown();
  memory_limit_watchdog.Stop();
  const bool made_room = blox7::runtime::OwnerMakesRoom();
  if (runtime_status == EXIT_SUCCESS || made_room) {
    std::cout.flush();
    std::cerr.flush();
    std::_Exit(made_room ? blox7::runtime::kMadeRoomExit : EXIT_SUCCESS);
  }
  return runtime_status;
}
