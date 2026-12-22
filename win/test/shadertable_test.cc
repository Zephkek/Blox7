#include <algorithm>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <utility>
#include <vector>

#include "direct3d9/table_file.h"
#include "update/shader_table.h"

namespace {

namespace fs = std::filesystem;
using blox7::update::PrepareShaderTable;
using blox7::update::ShaderTableReady;
using blox7::update::ShaderTableRequest;
using blox7::update::ShaderTableResult;

int g_failed;

void check(bool ok, const std::string& what) {
  std::printf("%s %s\n", ok ? "ok  " : "FAIL", what.c_str());
  if (!ok) g_failed = 1;
}

std::string read(const fs::path& file) {
  std::ifstream in(file, std::ios::binary);
  return std::string(std::istreambuf_iterator<char>(in), {});
}

void write(const fs::path& file, const std::string& bytes) { std::ofstream(file, std::ios::binary | std::ios::trunc) << bytes; }

struct Run {
  ShaderTableResult result;
  std::vector<std::pair<std::size_t, std::size_t>> steps;
  double seconds = 0;
};

Run prepare(const ShaderTableRequest& request) {
  Run run;
  const auto began = std::chrono::steady_clock::now();
  run.result = PrepareShaderTable(request, [&](std::size_t done, std::size_t total) { run.steps.emplace_back(done, total); });
  run.seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - began).count();
  std::printf("     %.2f s, %zu steps, %s%s\n", run.seconds, run.steps.size(), run.result.made.c_str(), run.result.error.c_str());
  return run;
}

std::ptrdiff_t files_left(const fs::path& folder) { return std::distance(fs::directory_iterator(folder), fs::directory_iterator()); }

}  // namespace

int main(int argc, char** argv) {
  std::setvbuf(stdout, nullptr, _IONBF, 0);
  if (argc != 5) {
    std::printf("usage: shadertable_test <folder of b7shaders.exe> <payload folder> <build id> <version>\n");
    return 2;
  }
  const fs::path root = "/tmp/shadertable";
  fs::remove_all(root);
  ShaderTableRequest request{argv[1], argv[2], argv[3], argv[4], root / "caché"};
  const fs::path folder = request.cache_root / B9SH_CACHE_DIR;

  const Run first = prepare(request);
  const std::string made = read(first.result.table);
  check(first.result && ShaderTableReady(first.result.table, request.build_id) && first.result.made.rfind("made ", 0) == 0,
        "the first start makes the table");
  check(!first.steps.empty() && std::is_sorted(first.steps.begin(), first.steps.end()) &&
            first.steps.back().first == first.steps.back().second && first.steps.back().second > 1000,
        "progress only goes up, to the last shader");
  const Run second = prepare(request);
  check(second.result && second.steps.empty() && second.result.made.empty() && second.seconds < 1, "the next start only looks at it");
  check(!ShaderTableReady(first.result.table, std::string(40, '0')), "it doesn't pass for another Roblox");

  std::string bytes = made;
  bytes[bytes.size() / 2] ^= 4;
  write(first.result.table, bytes);
  const Run damaged = prepare(request);
  check(damaged.result && read(damaged.result.table) == made, "a damaged table is made again, the same as before");
  bytes = made;
  auto* const header = reinterpret_cast<B9ShFile*>(bytes.data());
  header->revision = B9SH_REVISION - 1;
  header->content_hash = b9sh_xxh64(bytes.data() + B9SH_HASHED_FROM, bytes.size() - B9SH_HASHED_FROM, 0);
  write(first.result.table, bytes);
  const Run older = prepare(request);
  check(older.result && read(older.result.table) == made, "so is one from an older Blox7");
  check(damaged.seconds < first.seconds && older.seconds < first.seconds, "both faster, with the compiled shaders that were kept");

  write(folder / (std::string(40, 'a') + B9SH_FILE_SUFFIX), "left over");
  fs::remove(first.result.table);
  check(prepare(request).result && !fs::exists(folder / (std::string(40, 'a') + B9SH_FILE_SUFFIX)), "the table of a Roblox that is gone goes too");

  ShaderTableRequest broken = request;
  broken.build_id = std::string(40, 'b');
  broken.payload_directory = root / "nothing";
  check(!prepare(broken).result, "a payload without shaders is refused");
  broken = request;
  broken.build_id = std::string(40, 'b');
  broken.programs = root / "nothing";
  check(!prepare(broken).result, "so is a runtime without the program");
  check(files_left(folder) == 2, "nothing half written is left behind");
  fs::remove_all(root);
  std::printf(g_failed ? "FAILED\n" : "ok\n");
  return g_failed;
}
