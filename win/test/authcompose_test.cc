#include <sys/stat.h>
#include <unistd.h>

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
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
  StoredCookie Load(const std::filesystem::path& profile) override {
    StoredCookie result;
    result.from_secret_store = true;
    const bool record = IsIdentity(profile);
    identity_loads += record;
    const std::string& sealed = record ? identity : value;
    if (!sealed.empty()) {
      result.status = StoredCookieStatus::kFound;
      result.value = sealed;
    }
    return result;
  }
  bool Store(const std::filesystem::path& profile, const std::string& cookie) override {
    if (IsIdentity(profile)) {
      if (refuse_identity) return false;
      ++identity_stores;
      identity = cookie;
      return true;
    }
    ++stores;
    value = cookie;
    return true;
  }
  bool Clear(const std::filesystem::path& profile) override {
    if (IsIdentity(profile)) {
      identity.clear();
      return true;
    }
    ++clears;
    value.clear();
    return true;
  }
  void Warn(std::string_view) override {}

  static bool IsIdentity(const std::filesystem::path& profile) { return profile.extension() == ".identity"; }

  std::string value;
  std::string identity;
  int stores = 0;
  int clears = 0;
  int identity_loads = 0;
  int identity_stores = 0;
  bool refuse_identity = false;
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

std::filesystem::path PlainIdentity() { return CookieFile().string() + ".identity"; }

std::string Slurp(const std::filesystem::path& path) {
  std::ifstream file(path, std::ios::binary);
  return std::string(std::istreambuf_iterator<char>(file), {});
}

void RealDpapi(const std::shared_ptr<MemorySecretStore>& fake) {
  const std::shared_ptr<blox7::runtime::RobloxSecretStore> real = blox7::runtime::OpenRobloxSecretStore();
  fake->value.clear();
  check(real->Store(CookieFile(), ".ROBLOSECURITY=COOKIE_R"), "a cookie seals with dpapi");
  MapEnvironment environment;
  environment.values["HOME"] = kRoot;
  environment.values["BLOX7_DATA_ROOT"] = std::string(kRoot) + "/data";
  const blox7::runtime::RuntimePaths paths = blox7::runtime::RuntimePaths::FromEnvironment(environment, kRoot);
  for (const Answer answer : {Answer::kIdentity, Answer::kUnreachable}) {
    auto http = std::make_shared<ScriptedHttpClient>();
    http->answer = answer;
    blox7::services::AuthService auth_service(*http);
    const AuthRuntimeComposition composition =
        blox7::runtime::ComposeAuthRuntime(environment, paths, auth_service, http, real, nullptr);
    check(composition.status == AuthRuntimeStatus::kAuthenticated && composition.account_identity.user_id == 42,
          answer == Answer::kIdentity ? "with dpapi a checked cookie starts signed in"
                                      : "with dpapi an unreachable check reads the sealed identity back");
  }
  const std::string sealed = Slurp(PlainIdentity().string() + ".dpapi");
  check(!sealed.empty() && sealed.find("tester") == std::string::npos && sealed.find("user_id") == std::string::npos &&
            !std::filesystem::exists(PlainIdentity()),
        "the identity on disk is a dpapi blob, no name or digest in plain text");
  (void)real->Clear(CookieFile());
  (void)real->Clear(PlainIdentity());
}

}  // namespace

int main() {
  std::error_code ignored;
  std::filesystem::remove_all(kRoot, ignored);
  std::filesystem::create_directories(std::string(kRoot) + "/data/auth", ignored);
  chmod((std::string(kRoot) + "/data/auth").c_str(), 0700);

  auto secrets = std::make_shared<MemorySecretStore>();
  secrets->value = ".ROBLOSECURITY=COOKIE_A";
  {
    {
      std::ofstream legacy(PlainIdentity(), std::ios::binary);
      legacy << R"({"cookie":"0","user_id":42,"username":"tester","display_name":"Tester"})";
    }
    const Run run = Compose(secrets, Answer::kIdentity);
    check(run.composition.status == AuthRuntimeStatus::kAuthenticated &&
              run.composition.account_identity.user_id == 42,
          "a sealed cookie that checks out starts signed in");
    check(secrets->stores == 0, "the sealed cookie is not sealed and written again (" +
                                    std::to_string(secrets->stores) + " writes)");
    check(secrets->identity_stores == 1 && secrets->identity.find("\"username\":\"tester\"") != std::string::npos,
          "the checked identity is sealed like the cookie");
    check(!std::filesystem::exists(PlainIdentity()), "a plain text identity is removed once the identity is sealed");
  }
  {
    const int loads = secrets->identity_loads;
    const Run run = Compose(secrets, Answer::kIdentity);
    check(run.composition.status == AuthRuntimeStatus::kAuthenticated && secrets->identity_loads == loads + 1 &&
              secrets->identity_stores == 1,
          "the next launch unseals the identity once and does not seal it again (" +
              std::to_string(secrets->identity_loads - loads) + " reads)");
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
    secrets->identity.clear();
    secrets->refuse_identity = true;
    const int stores = secrets->identity_stores;
    const Run checked = Compose(secrets, Answer::kIdentity);
    struct stat plain{};
    check(checked.composition.status == AuthRuntimeStatus::kAuthenticated && secrets->identity.empty() &&
              stat(PlainIdentity().c_str(), &plain) == 0 && (plain.st_mode & 077) == 0 &&
              Slurp(PlainIdentity()).find("\"username\":\"tester\"") != std::string::npos,
          "where sealing fails the identity is kept in the private identity file, like the cookie");
    const Run offline = Compose(secrets, Answer::kUnreachable);
    check(offline.composition.status == AuthRuntimeStatus::kAuthenticated &&
              offline.composition.account_identity.user_id == 42,
          "and an unreachable sign-in check still starts with it");
    secrets->refuse_identity = false;
    const Run sealed = Compose(secrets, Answer::kIdentity);
    check(sealed.composition.status == AuthRuntimeStatus::kAuthenticated && secrets->identity_stores == stores + 1 &&
              !secrets->identity.empty() && !std::filesystem::exists(PlainIdentity()),
          "once sealing works again the identity is sealed and the private file is removed");
    secrets->refuse_identity = true;
    secrets->identity.clear();
    (void)Compose(secrets, Answer::kIdentity);
    secrets->refuse_identity = false;
    secrets->identity = "{}";
    check(std::filesystem::exists(PlainIdentity()), "both kinds of identity record are on disk before the next check");
  }
  {
    secrets->value = ".ROBLOSECURITY=COOKIE_A";
    const Run run = Compose(secrets, Answer::kRejected);
    check(run.composition.status == AuthRuntimeStatus::kInvalidCredentials, "a rejected cookie still fails");
    check(secrets->value.empty() && secrets->clears == 1, "a rejected cookie is still retired");
    check(secrets->identity.empty() && !std::filesystem::exists(PlainIdentity()),
          "a rejected cookie's identity is removed, sealed and private file both");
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

  RealDpapi(secrets);
  std::filesystem::remove_all(kRoot, ignored);
  std::printf(g_failed ? "FAILED\n" : "ok\n");
  return g_failed;
}
