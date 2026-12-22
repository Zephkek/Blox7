#ifndef BLOX7_RUNTIME_D3D9_FAILURE_H_
#define BLOX7_RUNTIME_D3D9_FAILURE_H_

#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace blox7 {
namespace runtime {

inline constexpr int kDirect3D9ExitCode = 0xD3D9;
inline constexpr std::string_view kDirect3D9FailureHeader =
    "blox7 direct3d9 failure 1";
inline constexpr std::string_view kDirect3D9FailureFile = "d3d9-failure.txt";

struct Direct3D9Failure {
  long pid = 0;
  std::string kind;
  std::string gpu;
  std::string driver;
  std::string reason;
  std::string detail;
};

std::string Direct3D9FailureLine(std::string_view text, std::size_t limit);
std::string FormatDirect3D9Failure(const Direct3D9Failure& failure);
bool ParseDirect3D9Failure(std::string_view text, Direct3D9Failure* failure);
std::vector<std::string> Direct3D9FailureLogLines(const Direct3D9Failure& failure);
bool WriteDirect3D9Failure(const std::filesystem::path& file,
                           const Direct3D9Failure& failure,
                           std::string* error);

void ConfigureDirect3D9Failure(const std::filesystem::path& file,
                               std::string_view gpu);
void SetDirect3D9FailureAdapter(std::string_view gpu, std::string_view driver);
std::filesystem::path Direct3D9FailurePath();
bool RecordDirect3D9Failure(std::string_view kind, std::string_view reason,
                            std::string_view detail = {});
[[noreturn]] void EndDirect3D9(std::string_view kind, std::string_view reason,
                               std::string_view detail = {});

}  // namespace runtime
}  // namespace blox7

#endif  // BLOX7_RUNTIME_D3D9_FAILURE_H_
