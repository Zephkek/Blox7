#include "runtime/command_line.h"

#include <cstdlib>
#include <sstream>
#include <string>
#include <string_view>

#include "compat/guest_abi.h"
#include "runtime/roblox_launch_uri.h"

namespace blox7 {
namespace runtime {
namespace {

bool ReadOptionValue(int argc, const char* const argv[], int* index,
                     std::string_view option, std::string* value,
                     std::string* error) {
  if (*index + 1 >= argc || argv[*index + 1] == nullptr ||
      argv[*index + 1][0] == '\0' ||
      std::string(argv[*index + 1]).rfind("--", 0) == 0) {
    *error = "missing value for " + std::string(option);
    return false;
  }
  *value = argv[++(*index)];
  return true;
}

void SecureErase(char* data, std::size_t size) {
  volatile char* bytes = data;
  for (std::size_t index = 0; bytes != nullptr && index < size; ++index) {
    bytes[index] = '\0';
  }
}

Status TakeLaunchLink(std::string_view uri, CommandLineOptions* options) {
  RobloxLaunchLink link;
  const Status status = ParseRobloxLaunchLink(uri, &link);
  if (!status.ok()) {
    return status;
  }
  options->website_link = true;
  options->website_link_needs_sign_in = link.needs_sign_in;
  options->website_ticket = std::move(link.auth_ticket);
  options->website_launch_time_ms = link.launch_time_ms;
  if (link.request.has_value()) {
    options->launch_request_json = std::move(link.request->canonical_json);
  }
  return status;
}

}  // namespace

CommandLineParseResult ParseCommandLine(int argc, const char* const argv[]) {
  CommandLineParseResult result;
  if (argc > 0 && argv != nullptr && argv[0] != nullptr && argv[0][0] != '\0') {
    result.options.program_name = argv[0];
  }
  for (int index = 1; index < argc; ++index) {
    if (argv == nullptr || argv[index] == nullptr) {
      result.error = "invalid null command-line argument";
      return result;
    }
    const std::string_view argument = argv[index];
    if (argument == "--help" || argument == "-h") {
      result.options.mode = CommandMode::kHelp;
      return result;
    }
    if (argument == "--allow-unverified-build") {
      result.options.allow_unverified_build = true;
    } else if (argument == "--launch-uri") {
      if (result.options.website_link) {
        result.error = "duplicate option: --launch-uri";
        return result;
      }
      if (!ReadOptionValue(argc, argv, &index, argument,
                           &result.options.raw_launch_argument,
                           &result.error)) {
        return result;
      }
      const Status launch_status =
          TakeLaunchLink(result.options.raw_launch_argument, &result.options);
      if (!launch_status.ok()) {
        SecureErase(result.options.raw_launch_argument.data(),
                    result.options.raw_launch_argument.size());
        result.options.raw_launch_argument.clear();
        result.error = "invalid Roblox launch URI: " + launch_status.message();
        return result;
      }
      result.options.launch_argument_index = index;
    } else if (!argument.empty() && argument.front() != '-' &&
               !result.options.website_link) {
      const Status launch_status = TakeLaunchLink(argument, &result.options);
      if (!launch_status.ok()) {
        result.error = "unknown argument";
        return result;
      }
      result.options.raw_launch_argument = std::string(argument);
      result.options.launch_argument_index = index;
    } else if (argument != "--windowed") {
      result.error = !argument.empty() && argument.front() != '-'
                         ? "unknown argument"
                         : "unknown option: " + std::string(argument);
      return result;
    }
  }
  return result;
}

void ScrubCommandLineLaunchArguments(CommandLineOptions* options, int argc,
                                     char* argv[]) {
  if (options == nullptr) return;
  SecureErase(options->website_ticket.data(), options->website_ticket.size());
  options->website_ticket.clear();
  if (options->raw_launch_argument.empty()) return;
  const int argument_index = options->launch_argument_index;
  if (argv != nullptr && argument_index > 0 && argument_index < argc &&
      argv[argument_index] != nullptr) {
    SecureErase(argv[argument_index], options->raw_launch_argument.size());
  }
  SecureErase(options->raw_launch_argument.data(),
              options->raw_launch_argument.size());
  options->raw_launch_argument.clear();
  SecureErase(options->launch_request_json.data(),
              options->launch_request_json.size());
  options->launch_request_json.clear();
  options->launch_argument_index = -1;
}

std::string CommandLineUsage(const std::string& program_name) {
  std::ostringstream usage;
  usage
      << "Usage: " << (program_name.empty() ? "blox7" : program_name)
      << " [options] [roblox-uri]\n\n"
      << "Normal startup downloads and activates a verified managed "
      << compat::kGuestAbi
      << " Roblox payload automatically.\n\n"
      << "Options:\n"
      << "  --allow-unverified-build Run a known but unverified Build-ID "
         "profile\n"
      << "  --launch-uri <uri>       Join from a roblox: or roblox-player: "
         "website link\n"
      << "  --help, -h               Show this help\n\n"
      << "Auth:\n"
      << "  When no saved Roblox session is found, Roblox's welcome screen "
         "opens with the native sign-in flow.\n"
      << "  Set BLOX7_NATIVE_LOGIN=0 to use the optional WebView sign-in "
         "window.\n"
      << "  Roblox may still open a WebView for required verification "
         "challenges.\n"
      << "  New credentials are stored privately.\n\n"
      << "Additional runtime options are available as BLOX7_* environment "
         "variables.\n";
  return usage.str();
}

}  // namespace runtime
}  // namespace blox7
