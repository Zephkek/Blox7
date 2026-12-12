#include <sys/stat.h>

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#include "runtime/environment.h"
#include "runtime/runtime_config_bootstrap.h"
#include "runtime/runtime_config_file.h"
#include "services/client_settings_service.h"

namespace fs = std::filesystem;

static int g_failures = 0;

static void Check(bool ok, const char* what) {
  std::printf("%s %s\n", ok ? "ok  " : "FAIL", what);
  if (!ok) ++g_failures;
}

static void Write(const fs::path& path, const std::string& text) {
  std::ofstream(path, std::ios::binary | std::ios::trunc) << text;
}

static std::string Read(const fs::path& path) {
  std::ifstream in(path, std::ios::binary);
  return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

int main() {
  const fs::path dir = "/tmp/damaged";
  fs::remove_all(dir);
  const fs::path config = dir / "config.yaml", aside = dir / "config.yaml.damaged";
  auto made = blox7::runtime::EnsureRuntimeConfigFile(config);
  const std::string fresh = Read(config);
  Check(made && made.created() && made.damaged.empty() && fresh.size() > 1000, "a missing config.yaml is created");
  auto kept = blox7::runtime::EnsureRuntimeConfigFile(config);
  Check(kept && !kept.created() && kept.damaged.empty() && Read(config) == fresh, "a good one is left alone");

  for (const std::string& broken : {std::string(), std::string(4096, '\0'), fresh.substr(0, 300) + std::string(500, '\0')}) {
    Write(config, broken);
    auto result = blox7::runtime::EnsureRuntimeConfigFile(config);
    const std::string what = broken.empty() ? "an empty config.yaml" : broken[0] ? "a half-written config.yaml" : "a zero-filled config.yaml";
    Check(result && result.created() && result.damaged == aside && Read(config) == fresh && Read(aside) == broken,
          (what + " is replaced and kept aside").c_str());
  }

  const std::string mistake = "graphics:\n  backend: \"vul\nwindow: [\n";
  Write(config, mistake);
  auto typo = blox7::runtime::EnsureRuntimeConfigFile(config);
  Check(typo && !typo.created() && typo.damaged.empty() && Read(config) == mistake, "a typing mistake stays, for its owner to fix");

  const blox7::runtime::ProcessEnvironment environment;
  Write(config, "graphics:\n  backend: opengl\n  ray_tracing: on\nwindow:\n  width: 1280\nlater_section:\n  a: 1\n");
  auto newer = blox7::runtime::LoadRuntimeConfig(environment, config);
  Check(newer && newer.file_loaded && newer.unknown_keys == std::vector<std::string>{"graphics.ray_tracing"} &&
            newer.config.window().width == 1280,
        ("a setting from a newer Blox7 is skipped, the others count (" + newer.error + ")").c_str());

  const fs::path flags = dir / "fflags.json";
  for (const std::string& broken : {std::string(), std::string(64, '\0')}) {
    Write(flags, broken);
    auto merged = blox7::services::LoadAndMergeFflagsFile(flags, "{\"a\":\"1\"}");
    Check(merged.error.empty() && merged.damaged && !merged.loaded && merged.json == "{\"a\":\"1\"}",
          broken.empty() ? "an empty fflags.json is skipped" : "a zero-filled fflags.json is skipped");
  }
  Write(flags, "{\"b\":\"2\"}");
  auto good = blox7::services::LoadAndMergeFflagsFile(flags, "{\"a\":\"1\"}");
  Check(good.error.empty() && good.loaded && !good.damaged && good.count == 1, "a good one is merged");
  Write(flags, "{\"b\":");
  Check(!blox7::services::LoadAndMergeFflagsFile(flags, "{}").error.empty(), "a typing mistake is still an error");
  fs::remove_all(dir);
  std::printf(g_failures ? "FAILED\n" : "ok\n");
  return g_failures ? 1 : 0;
}
