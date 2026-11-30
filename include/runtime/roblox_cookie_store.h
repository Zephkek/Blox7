#ifndef BLOX7_RUNTIME_ROBLOX_COOKIE_STORE_H_
#define BLOX7_RUNTIME_ROBLOX_COOKIE_STORE_H_

#include <filesystem>
#include <memory>
#include <string>
#include <string_view>

namespace blox7::runtime {

enum class StoredCookieStatus { kFound, kMissing, kUnavailable };

struct StoredCookie {
  StoredCookieStatus status = StoredCookieStatus::kMissing;
  std::string value;
  std::string error;
  bool from_secret_store = false;
};

class RobloxSecretStore {
 public:
  virtual ~RobloxSecretStore() = default;
  virtual StoredCookie Load(const std::filesystem::path& profile) = 0;
  virtual bool Store(const std::filesystem::path& profile,
                     const std::string& cookie) = 0;
  virtual bool Clear(const std::filesystem::path& profile) = 0;
  virtual void Warn(std::string_view message);
};

std::shared_ptr<RobloxSecretStore> OpenRobloxSecretStore();

StoredCookie ReadRobloxCookieFile(const std::filesystem::path& path,
                                  bool required = false);

StoredCookie LoadManagedRobloxCookie(const std::filesystem::path& path,
                                     RobloxSecretStore& secrets);

}  // namespace blox7::runtime

#endif  // BLOX7_RUNTIME_ROBLOX_COOKIE_STORE_H_
