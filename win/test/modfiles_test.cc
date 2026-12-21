#include <dlfcn.h>
#include <unistd.h>

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>

#include "libc_shim/libc_shim.h"

namespace {

struct AAsset;
AAsset* (*g_open)(void*, const char*, int);
off_t (*g_length)(AAsset*);
int (*g_read)(AAsset*, void*, size_t);
void (*g_close)(AAsset*);
int g_failed;

void expect(bool ok, const char* what) {
  std::printf("%s %s\n", ok ? "ok  " : "FAIL", what);
  if (!ok) g_failed = 1;
}

void put(const std::filesystem::path& file, const std::string& text) {
  std::filesystem::create_directories(file.parent_path());
  std::ofstream(file, std::ios::binary) << text;
}

std::string read(const char* name) {
  int manager = 0;
  AAsset* asset = g_open(&manager, name, 0);
  if (asset == nullptr) return "(none)";
  std::string text(static_cast<size_t>(g_length(asset)), '\0');
  const int got = g_read(asset, text.data(), text.size());
  g_close(asset);
  return got == static_cast<int>(text.size()) ? text : "(short read)";
}

}  // namespace

int main(int argc, char** argv) {
  if (argc < 2) {
    std::printf("usage: modfiles_test <path of libandroid.so>\n");
    return 2;
  }
  const std::filesystem::path base = "/tmp/modfiles-" + std::to_string(getpid());
  const std::filesystem::path assets = base / "payload/assets", mods = base / "mods";
  put(assets / "content/fonts/Montserrat-Regular.ttf", "shipped font");
  put(assets / "content/fonts/families/Montserrat.json", "shipped family");
  put(assets / "content/configs/Settings.json", "shipped settings");
  put(mods / "content/fonts/families/Montserrat.json", "own family");
  put(mods / "content/fonts/GothamSSm-Book.otf", "own font");
  put(mods / "content/textures/Added.png", "own texture");
  put(mods / "content/configs/Settings.json", "own settings");
  put(mods / "content/scripts/Added.lua", "own script");
  put(mods / "content/fonts/gothamssm-light.otf", "own light");
  put(mods / "content/Sky/Added.png", "own sky");
  setenv("BLOX7_ASSET_PATH", (assets / "content/").c_str(), 1);
  setenv("BLOX7_MODS_DIR", mods.c_str(), 1);
  unsetenv("BLOX7_ASSET_ROOT");
  unsetenv("BLOX7_FONT_FILE");
  libc_shim::ConfigureModPathMappings();
  void* stub = dlopen(argv[1], RTLD_NOW);
  if (stub == nullptr) {
    std::printf("FAILED: dlopen %s: %s\n", argv[1], dlerror());
    return 1;
  }
  g_open = reinterpret_cast<decltype(g_open)>(dlsym(stub, "AAssetManager_open"));
  g_length = reinterpret_cast<decltype(g_length)>(dlsym(stub, "AAsset_getLength"));
  g_read = reinterpret_cast<decltype(g_read)>(dlsym(stub, "AAsset_read"));
  g_close = reinterpret_cast<decltype(g_close)>(dlsym(stub, "AAsset_close"));
  if (!g_open || !g_length || !g_read || !g_close) return 2;

  expect(read("content/fonts/families/Montserrat.json") == "own family",
         "a font family file in the mods folder replaces Roblox's");
  expect(read("content/fonts/GothamSSm-Book.otf") == "own font", "a font Roblox doesn't ship opens from the mods folder");
  expect(read("content/textures/Added.png") == "own texture", "other media Roblox doesn't ship opens too");
  expect(read("content/fonts/Montserrat-Regular.ttf") == "shipped font", "shipped files without a mod still open");
  expect(read("content/configs/Settings.json") == "shipped settings",
         "a .json outside the font families is not taken from the mods folder");
  expect(read("content/scripts/Added.lua") == "(none)", "a script in the mods folder is not added");
  expect(read("content/fonts/Missing.ttf") == "(none)", "a name in neither place still fails");
  expect(read("content/fonts/../fonts/GothamSSm-Book.otf") == "(none)", "a name with .. is refused");
  expect(read("content/fonts/GothamSSm-Light.otf") == "own light", "file names in the mods folder match in any case");
  expect(read("content/sky/Added.png") == "own sky", "folder names in the mods folder match in any case");
  put(base / "mods2/Content/Fonts/Families/BuilderSans.json", "own builder");
  put(assets / "content/fonts/families/BuilderSans.json", "shipped builder");
  setenv("BLOX7_MODS_DIR", (base / "mods2").c_str(), 1);
  libc_shim::ConfigureModPathMappings();
  expect(read("content/fonts/families/BuilderSans.json") == "own builder",
         "a font family file in differently cased folders is taken too");
  std::filesystem::remove_all(base);
  if (!g_failed) std::printf("ok\n");
  return g_failed;
}
