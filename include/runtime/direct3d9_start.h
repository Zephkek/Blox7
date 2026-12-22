#ifndef BLOX7_RUNTIME_DIRECT3D9_START_H_
#define BLOX7_RUNTIME_DIRECT3D9_START_H_

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>

#include "direct3d9/host.h"

namespace blox7 {
namespace runtime {

struct Direct3D9StartResult {
  bool ok = false;
  std::string kind;
  std::string reason;
  std::string log;
  std::string record;
};

struct Direct3D9TextureMemory {
  std::uint64_t card = 0;
  std::uint32_t streamed_mb = 0;
};

const Blox7D3D9Host& Direct3D9Host();
Direct3D9StartResult StartDirect3D9(const std::filesystem::path& failure_file,
                                    const std::string& gpu_choice,
                                    const std::string& refusal);
bool Direct3D9Started();
bool InstallDirect3D9(std::uintptr_t libroblox_base,
                      const std::filesystem::path& cache_root,
                      std::string* error);
bool MergeDirect3D9ClientSettingsOverrides(const std::string& base_json,
                                           std::string* merged_json,
                                           std::uint32_t* pinned,
                                           std::uint32_t* replaced,
                                           std::string* error);
Direct3D9TextureMemory Direct3D9TexturesNow();
std::string Direct3D9FailureDetail();
void StartDirect3D9LogDrain();
void DrainDirect3D9Log();
void QuitDirect3D9();
void TraceOpenGl(std::uintptr_t libroblox_base,
                 const std::filesystem::path& cache_root);

}  // namespace runtime
}  // namespace blox7

#endif  // BLOX7_RUNTIME_DIRECT3D9_START_H_
