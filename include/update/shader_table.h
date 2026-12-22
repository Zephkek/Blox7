#ifndef BLOX7_UPDATE_SHADER_TABLE_H_
#define BLOX7_UPDATE_SHADER_TABLE_H_

#include <cstddef>
#include <filesystem>
#include <functional>
#include <string>

namespace blox7::update {

struct ShaderTableRequest {
  std::filesystem::path programs;
  std::filesystem::path payload_directory;
  std::string build_id;
  std::string version_name;
  std::filesystem::path cache_root;
};

struct ShaderTableResult {
  std::filesystem::path table;
  std::string made;
  std::string error;

  explicit operator bool() const { return error.empty(); }
};

using ShaderTableProgress =
    std::function<void(std::size_t done, std::size_t total)>;

bool ShaderTableReady(const std::filesystem::path& table,
                      const std::string& build_id);
ShaderTableResult PrepareShaderTable(const ShaderTableRequest& request,
                                     const ShaderTableProgress& progress);

}  // namespace blox7::update

#endif  // BLOX7_UPDATE_SHADER_TABLE_H_
