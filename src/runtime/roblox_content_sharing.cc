#include "runtime/roblox_content_sharing.h"

#include <nlohmann/json.hpp>

namespace blox7 {
namespace runtime {

bool ContentSharingTextToCopy(std::string_view method, std::string_view payload, std::string* text) {
  const char* key = method == "shareUrl" ? "url"
                    : method == "setClipboardText" || method == "shareText" ? "text"
                                                                            : nullptr;
  if (key == nullptr || text == nullptr || payload.empty() || payload.size() > 2 * kMaximumCopiedTextBytes)
    return false;
  const nlohmann::json json = nlohmann::json::parse(payload.begin(), payload.end(), nullptr, false);
  if (!json.is_object()) return false;
  const auto found = json.find(key);
  if (found == json.end() || !found->is_string()) return false;
  const std::string& value = found->get_ref<const std::string&>();
  if (value.empty() || value.size() > kMaximumCopiedTextBytes) return false;
  *text = value;
  return true;
}

}  // namespace runtime
}  // namespace blox7
