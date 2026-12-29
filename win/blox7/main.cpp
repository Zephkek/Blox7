#include <windows.h>
#include <shellapi.h>

#include <cwchar>
#include <future>
#include <string>
#include <vector>

#include "../boot/boot.h"
#include "../webview2/wv2setup.h"
#include "blox7.h"

extern "C" {
__declspec(dllexport) DWORD NvOptimusEnablement = 1;
__declspec(dllexport) int AmdPowerXpressRequestHighPerformance = 1;
}

namespace {

bool starts_with(const wchar_t* text, const wchar_t* prefix) { return _wcsnicmp(text, prefix, wcslen(prefix)) == 0; }

bool is_link(const wchar_t* text) { return starts_with(text, L"roblox:") || starts_with(text, L"roblox-player:"); }

bool from_shortcut(const wchar_t* text) { return wcscmp(text, L"--roblox") == 0; }

bool wants_play(int argc, wchar_t** argv) {
  if (argc < 2) return false;
  return wcscmp(argv[1], L"--play") == 0 || wcscmp(argv[1], L"--w32-run") == 0 || is_link(argv[1]) ||
         from_shortcut(argv[1]);
}

int play(int argc, wchar_t** argv) {
  if (blox7::old_processor()) {
    MessageBoxW(nullptr, blox7::kOldProcessorLine, L"Blox7", MB_ICONERROR | MB_SETFOREGROUND | MB_TOPMOST);
    return 1;
  }
  if (is_link(argv[1]) || from_shortcut(argv[1])) AllowSetForegroundWindow(ASFW_ANY);
  boot_set_product(L"Blox7");
  boot_prepare();
  const blox7::Paths paths = blox7::resolve_paths();
  std::future<std::string> roots =
      std::async(std::launch::async, blox7::windows_roots, blox7::saved_windows_roots(paths));
  if (wcscmp(argv[1], L"--w32-run") != 0) {
    wv2_refresh();
    if (blox7::webview2_setup_wanted(paths)) wv2_setup_spawn(paths.exe.c_str(), 0);
  }
  const std::wstring error = blox7::install_runtime(paths, nullptr);
  if (!error.empty()) boot_fail(error.c_str(), 0);
  if (is_link(argv[1]) || from_shortcut(argv[1])) blox7::start_watcher(paths, from_shortcut(argv[1]) ? L"" : argv[1]);
  blox7::hold_runtime(paths);
  blox7::prepare_data(paths);
  blox7::set_runtime_environment(paths);
  blox7::apply_launch_settings(paths);

  std::vector<std::wstring> args{paths.exe};
  if (wcscmp(argv[1], L"--w32-run") == 0) {
    for (int i = 1; i < argc; ++i) args.emplace_back(argv[i]);
  } else {
    const std::string program = blox7::posix_path(paths.runtime + L"\\bin\\blox7.so");
    if (program.empty()) boot_fail(L"the runtime folder is not on a drive letter", 0);
    args.emplace_back(L"--w32-run");
    args.emplace_back(blox7::widen(program));
    if (wcscmp(argv[1], L"--play") == 0) {
      for (int i = 2; i < argc; ++i) args.emplace_back(argv[i]);
    } else if (!from_shortcut(argv[1])) {
      args.emplace_back(argv[1]);  // links travel alone, a stray quote in one doesn't get to sneak options in
    }
  }
  std::vector<wchar_t*> raw;
  for (std::wstring& arg : args) raw.push_back(arg.data());
  raw.push_back(nullptr);
  const std::wstring bin = paths.runtime + L"\\bin\\";
  blox7::save_windows_roots(paths, roots.get());
  return boot_run(bin.c_str(), static_cast<int>(args.size()), raw.data());
}

}  // namespace

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int show) {
  blox7::keep_vista_frames();
  SetErrorMode(GetErrorMode() | SEM_FAILCRITICALERRORS);
  blox7::name_local_folder();
  int argc = 0;
  wchar_t** argv = CommandLineToArgvW(GetCommandLineW(), &argc);
  if (argv && argc >= 2 && wcscmp(argv[1], WV2_SETUP_SWITCH) == 0)
    return wv2_setup_run(argc >= 3 && wcscmp(argv[2], L"--now") == 0);
  if (argv && wants_play(argc, argv)) return play(argc, argv);
  if (argv && argc == 4 && wcscmp(argv[1], L"--watch") == 0) return blox7::watch_link(instance, argv[2], argv[3]);
  if (argv && argc == 2 && wcscmp(argv[1], L"--d3d9-check") == 0) return blox7::direct3d9_check();
  if (argv && argc == 2 && wcscmp(argv[1], L"--opengl-check") == 0) return blox7::opengl_check();
  if (argv && argc == 2 && wcscmp(argv[1], L"--starting") == 0) return blox7::show_start(instance);
  if (argv && argc == 2 && wcscmp(argv[1], L"--unpack") == 0) return blox7::unpack_update();
  if (argv && argc >= 3 && wcscmp(argv[1], L"--render-ui") == 0) return blox7::render_ui(argv[2], argc == 4 && wcscmp(argv[3], L"gdi") == 0);
  return blox7::run_launcher(instance, show);
}
