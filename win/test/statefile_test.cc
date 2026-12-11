#include <cstdio>
#include <filesystem>

#include <nlohmann/json.hpp>

#include "update/state_file.h"

namespace {

int g_failed;
int g_flushes;

void check(bool ok, const char* what) {
  std::printf("%s %s\n", ok ? "ok  " : "FAIL", what);
  if (!ok) g_failed = 1;
}

}  // namespace

extern "C" int fsync(int) {
  ++g_flushes;
  return 0;
}

int main() {
  namespace fs = std::filesystem;
  const fs::path root = "/tmp/statefile";
  fs::remove_all(root);
  const fs::path state = root / "update.json";
  check(blox7::update::WriteStateFile(state, {{"phase", "checking"}}), "the first status is written");
  check(blox7::update::WriteStateFile(state, {{"phase", "current"}}), "the status is replaced");
  check(blox7::update::ReadStateFile(state).value("phase", "") == "current", "the newest status is read back");
  std::size_t files = 0;
  for (const auto& entry : fs::directory_iterator(root)) files += entry.is_regular_file() ? 1 : 0;
  check(files == 1, "no temporary status file is left behind");
  check(g_flushes == 0, "status writes do not flush the disk");
  std::printf(g_failed ? "FAILED\n" : "ok\n");
  return g_failed;
}
