#ifndef BLOX7_COMPAT_GUEST_ABI_H_
#define BLOX7_COMPAT_GUEST_ABI_H_

#include <elf.h>
#include <string_view>

namespace blox7::compat {

inline constexpr std::string_view kGuestAbi = "x86_64";
inline constexpr std::string_view kGuestApkSplitName = "config.x86_64";
inline constexpr std::string_view kGuestSplitApkFile = "split_config.x86_64.apk";
inline constexpr std::string_view kGuestSplitApkHashKey = "x86_64_split_apk";
inline constexpr std::string_view kGuestCpuName = "x86_64";
inline constexpr int kGuestElfMachine = EM_X86_64;

inline constexpr std::string_view kGuestLibApkEntryPrefix = "lib/";

}  // namespace blox7::compat

#endif  // BLOX7_COMPAT_GUEST_ABI_H_
