#ifndef BLOX7_RUNTIME_COMMAND_LINE_H_
#define BLOX7_RUNTIME_COMMAND_LINE_H_

#include <cstdint>
#include <string>
#include <vector>

namespace blox7 {
namespace runtime {

inline constexpr int kBadArgumentsExit = 64;
inline constexpr int kAlreadyRunningExit = 75;
inline constexpr int kMadeRoomExit = 76;

enum class CommandMode {
  kRun,
  kHelp,
};

struct CommandLineOptions {
  CommandMode mode = CommandMode::kRun;
  std::string program_name = "blox7";
  std::string raw_launch_argument;
  std::string launch_request_json;
  int launch_argument_index = -1;
  bool allow_unverified_build = false;
  bool website_link = false;
  bool website_link_needs_sign_in = false;
  std::string website_ticket;
  std::int64_t website_launch_time_ms = 0;
};

struct CommandLineParseResult {
  CommandLineOptions options;
  std::string error;

  explicit operator bool() const { return error.empty(); }
};

CommandLineParseResult ParseCommandLine(int argc, const char* const argv[]);
void ScrubCommandLineLaunchArguments(CommandLineOptions* options, int argc,
                                     char* argv[]);
std::string CommandLineUsage(const std::string& program_name);

}  // namespace runtime
}  // namespace blox7

#endif  // BLOX7_RUNTIME_COMMAND_LINE_H_
