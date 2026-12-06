#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>

#include <nlohmann/json.hpp>

#include "runtime/platform_cache_migration.h"

namespace {

using blox7::runtime::RememberKeyboardAndMouse;

int g_failed;

void check(bool ok, const char* what) {
  std::printf("%s %s\n", ok ? "ok  " : "FAIL", what);
  if (!ok) g_failed = 1;
}

std::string read(const std::filesystem::path& file) {
  std::ifstream in(file, std::ios::binary);
  return std::string(std::istreambuf_iterator<char>(in), {});
}

void write(const std::filesystem::path& file, const std::string& text) {
  std::ofstream(file, std::ios::binary | std::ios::trunc) << text;
}

nlohmann::json parsed(const std::filesystem::path& file) {
  return nlohmann::json::parse(read(file), nullptr, false);
}

std::string flag(const nlohmann::json& storage) {
  const auto found = storage.find("SessionWithKeyboardAndMouse");
  return found != storage.end() && found->is_string() ? found->get<std::string>() : "";
}

}  // namespace

int main(int argc, char** argv) {
  if (argc < 2) {
    std::printf("usage: appstorage_test <absolute scratch folder>\n");
    return 2;
  }
  const std::filesystem::path dir = std::filesystem::path(argv[1]) / "LocalStorage";
  const std::filesystem::path file = dir / "appStorage.json";
  std::error_code ignored;
  std::filesystem::remove_all(dir, ignored);
  bool written = false;
  std::string error;

  check(RememberKeyboardAndMouse(file, &written, &error) && written, "missing file is created");
  check(parsed(file) == nlohmann::json{{"SessionWithKeyboardAndMouse", "True"}}, "  it holds only the flag");

  const std::string done = "{\"UserId\":\"1\",\"SessionWithKeyboardAndMouse\":\"True\"}";
  write(file, done);
  written = true;
  check(RememberKeyboardAndMouse(file, &written, &error) && !written, "True is left alone");
  check(read(file) == done, "  the file is not rewritten");

  write(file, "{\"UserId\":\"1\",\"DeviceLevelTheme\":\"{\\\"1\\\":\\\"dark\\\"}\"}");
  check(RememberKeyboardAndMouse(file, &written, &error) && written, "a missing flag is added");
  const nlohmann::json kept = parsed(file);
  check(flag(kept) == "True" && kept.size() == 3 && kept.value("UserId", "") == "1" &&
            kept.value("DeviceLevelTheme", "") == "{\"1\":\"dark\"}",
        "  the other keys stay as they were");

  write(file, "{\"SessionWithKeyboardAndMouse\":\"False\",\"UserId\":\"1\"}");
  check(RememberKeyboardAndMouse(file, &written, &error) && written && flag(parsed(file)) == "True" &&
            parsed(file).size() == 2,
        "False becomes True");

  write(file, "{\"SessionWithKeyboardAndMouse\":true}");
  check(RememberKeyboardAndMouse(file, &written, &error) && written && flag(parsed(file)) == "True",
        "a non-string flag becomes the string True");

  const std::string broken = "{\"SessionWithKeyboardAndMouse\":";
  write(file, broken);
  error.clear();
  check(!RememberKeyboardAndMouse(file, &written, &error) && !error.empty() && read(file) == broken,
        "broken JSON is refused and left as it is");

  write(file, "[1,2]");
  check(!RememberKeyboardAndMouse(file, &written, &error) && read(file) == "[1,2]",
        "JSON that is not an object is refused and left as it is");

  check(!RememberKeyboardAndMouse("LocalStorage/appStorage.json", &written, &error), "a relative path is refused");

  int entries = 0;
  for (const auto& entry : std::filesystem::directory_iterator(dir, ignored)) {
    (void)entry;
    ++entries;
  }
  check(entries == 1, "no temporary files are left behind");

  std::filesystem::remove_all(dir, ignored);
  std::printf(g_failed ? "FAILED\n" : "ok\n");
  return g_failed;
}
