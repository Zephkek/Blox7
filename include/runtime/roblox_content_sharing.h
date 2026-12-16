#ifndef BLOX7_RUNTIME_ROBLOX_CONTENT_SHARING_H_
#define BLOX7_RUNTIME_ROBLOX_CONTENT_SHARING_H_

#include <cstddef>
#include <string>
#include <string_view>

namespace blox7 {
namespace runtime {

inline constexpr std::size_t kMaximumCopiedTextBytes = 64 * 1024;
inline constexpr const char* kContentSharingMethods[] = {"setClipboardText", "shareText", "shareUrl"};

bool ContentSharingTextToCopy(std::string_view method, std::string_view payload, std::string* text);

}  // namespace runtime
}  // namespace blox7

#endif
