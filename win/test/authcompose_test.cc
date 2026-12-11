#include <sys/stat.h>
#include <unistd.h>

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

#include "runtime/auth_runtime_composition.h"
#include "runtime/environment.h"
#include "runtime/roblox_cookie_store.h"
#include "runtime/runtime_paths.h"
#include "services/auth_service.h"
#include "services/http_client.h"

namespace {

using blox7::runtime::AuthRuntimeComposition;
using blox7::runtime::AuthRuntimeStatus;
using blox7::runtime::StoredCookie;
using blox7::runtime::StoredCookieStatus;
using blox7::services::HttpRequest;
using blox7::services::HttpResponse;

int g_failed;

void check(bool ok, const std::string& what) {
  std::printf("%s %s\n", ok ? "ok  " : "FAIL", what.c_str());
  if (!ok) g_failed = 1;
}

class MapEnvironment final : public blox7::runtime::Environment {
 public:
  std::optional<std::string> Get(std::string_view name) const override {
    const auto found = values.find(std::string(name));
    if (found == values.end()) return std::nullopt;
    return found->second;
  }
  std::map<std::string, std::string> values;
};

class MemorySecretStore final : public blox7::runtime::RobloxSecretStore {
 public:
  StoredCookie Load(const std::filesystem::path&) override {
    StoredCookie result;
    result.from_secret_store = true;
    if (!value.empty()) {
      result.status = StoredCookieStatus::kFound;
      result.value = value;
    }
    return result;
  }
  bool Store(const std::filesystem::path&, const std::string& cookie) override {
    ++stores;
    value = cookie;
    return true;
  }
  bool Clear(const std::filesystem::path&) override {
    ++clears;
    value.clear();
    return true;
  }
  void Warn(std::string_view) override {}

  std::string value;
  int stores = 0;
  int clears = 0;
};

enum class Answer { kIdentity, kUnreachable, kRejected };

class ScriptedHttpClient final : public blox7::services::HttpClient {
 public:
  HttpResponse Get(const HttpRequest&) override {
    ++requests;
    switch (answer) {
      case Answer::kIdentity:
        return {true, 200, R"({"id":42,"name":"tester","displayName":"Tester"})", {}};
      case Answer::kUnreachable:
        return {false, 0, {}, "Could not resolve host: users.roblox.com"};
      case Answer::kRejected:
        return {true, 401, R"({"errors":[]})", {}};
    }
    return {};
  }
  HttpResponse Post(const HttpRequest&, const std::string&) override { return {}; }

  Answer answer = Answer::kIdentity;
  int requests = 0;
};

constexpr const char kRoot[] = "/tmp/blox7-authcompose-test";

struct Run {
  AuthRuntimeComposition composition;
  int requests = 0;
};

Run Compose(const std::shared_ptr<MemorySecretStore>& secrets, Answer answer,
            const blox7::runtime::CheckedRobloxSession* checked = nullptr) {
  MapEnvironment environment;
  environment.values["HOME"] = kRoot;
  environment.values["BLOX7_DATA_ROOT"] = std::string(kRoot) + "/data";
  const blox7::runtime::RuntimePaths paths = blox7::runtime::RuntimePaths::FromEnvironment(environment, kRoot);
  auto http = std::make_shared<ScriptedHttpClient>();
  http->answer = answer;
  blox7::services::AuthService auth_service(*http);
  Run run;
  run.composition = blox7::runtime::ComposeAuthRuntime(environment, paths, auth_service, http, secrets, checked);
  run.requests = http->requests;
  return run;
}

std::filesystem::path CookieFile() { return std::string(kRoot) + "/data/auth/roblox.cookie"; }

}  // namespace

int main() {
  std::error_code ignored;
  std::filesystem::remove_all(kRoot, ignored);
  std::filesystem::create_directories(std::string(kRoot) + "/data/auth", ignored);
  chmod((std::string(kRoot) + "/data/auth").c_str(), 0700);

  auto secrets = std::make_shared<MemorySecretStore>();
  secrets->value = ".ROBLOSECURITY=COOKIE_A";
  {
    const Run run = Compose(secrets, Answer::kIdentity);
    check(run.composition.status == AuthRuntimeStatus::kAuthenticated &&
              run.composition.account_identity.user_id == 42,
          "a sealed cookie that checks out starts signed in");
    check(secrets->stores == 0, "the sealed cookie is not sealed and written again (" +
                                    std::to_string(secrets->stores) + " writes)");
  }
  {
    const Run run = Compose(secrets, Answer::kUnreachable);
    check(run.composition.status == AuthRuntimeStatus::kAuthenticated &&
              run.composition.account_identity.user_id == 42 &&
              run.composition.account_identity.username == "tester" &&
              run.composition.account_identity.display_name == "Tester" && !run.composition.credential.empty(),
          "an unreachable sign-in check starts with the saved sign-in and the last checked identity");
    check(secrets->value == ".ROBLOSECURITY=COOKIE_A", "the saved sign-in is kept");
  }
  {
    secrets->value = ".ROBLOSECURITY=COOKIE_C";
    const Run run = Compose(secrets, Answer::kUnreachable);
    check(run.composition.status == AuthRuntimeStatus::kUnavailable && !run.composition,
          "an identity checked for another cookie is never used");
    check(run.composition.error.find("Could not resolve host: users.roblox.com") != std::string::npos,
          "a sign-in check that can't reach roblox says why (" + run.composition.error + ")");
  }
  {
    secrets->value = ".ROBLOSECURITY=COOKIE_A";
    const Run run = Compose(secrets, Answer::kRejected);
    check(run.composition.status == AuthRuntimeStatus::kInvalidCredentials, "a rejected cookie still fails");
    check(secrets->value.empty() && secrets->clears == 1, "a rejected cookie is still retired");
    check(!std::filesystem::exists(CookieFile().string() + ".identity"), "a rejected cookie's identity is removed");
  }
  {
    secrets->value = ".ROBLOSECURITY=COOKIE_A";
    const Run run = Compose(secrets, Answer::kUnreachable);
    check(run.composition.status == AuthRuntimeStatus::kUnavailable && !run.composition,
          "the identity of a cookie roblox rejected never answers for it again");
  }
  {
    secrets->value.clear();
    secrets->stores = 0;
    {
      std::ofstream file(CookieFile(), std::ios::binary | std::ios::trunc);
      file << ".ROBLOSECURITY=COOKIE_B\n";
    }
    chmod(CookieFile().c_str(), 0600);
    const Run run = Compose(secrets, Answer::kIdentity);
    check(run.composition.status == AuthRuntimeStatus::kAuthenticated, "a plaintext cookie that checks out starts signed in");
    check(secrets->stores == 1 && secrets->value == ".ROBLOSECURITY=COOKIE_B",
          "a plaintext cookie still moves into the sealed store");
    check(!std::filesystem::exists(CookieFile()), "the plaintext cookie file is removed after the move");
  }
  {
    secrets->value.clear();
    const Run run = Compose(secrets, Answer::kUnreachable);
    check(run.composition.status == AuthRuntimeStatus::kGuest || run.composition.status == AuthRuntimeStatus::kInvalidCredentials,
          "with no saved cookie nothing is recalled");
  }

  {
    secrets->value = ".ROBLOSECURITY=COOKIE_D";
    const blox7::runtime::CheckedRobloxSession website{blox7::runtime::SecureRobloxCredential(".ROBLOSECURITY=COOKIE_D"),
                                                       {77, "website", "Website"}};
    const Run run = Compose(secrets, Answer::kUnreachable, &website);
    check(run.requests == 0 && run.composition.status == AuthRuntimeStatus::kAuthenticated &&
              run.composition.account_identity.user_id == 77,
          "a cookie the website join just checked is not checked again (" + std::to_string(run.requests) + " requests)");
  }
  {
    secrets->value = ".ROBLOSECURITY=COOKIE_E";
    const blox7::runtime::CheckedRobloxSession website{blox7::runtime::SecureRobloxCredential(".ROBLOSECURITY=COOKIE_D"),
                                                       {77, "website", "Website"}};
    const Run run = Compose(secrets, Answer::kIdentity, &website);
    check(run.requests == 1 && run.composition.account_identity.user_id == 42,
          "a check made for another cookie is not reused");
  }

  std::filesystem::remove_all(kRoot, ignored);
  std::printf(g_failed ? "FAILED\n" : "ok\n");
  return g_failed;
}
