#include <windows.h>
#include <shellapi.h>

#include <cwchar>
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

bool wants_play(int argc, wchar_t** argv) {
  if (argc < 2) return false;
  return wcscmp(argv[1], L"--play") == 0 || wcscmp(argv[1], L"--w32-run") == 0 || starts_with(argv[1], L"roblox:") ||
         starts_with(argv[1], L"roblox-player:");
}

bool play_as(const std::wstring& exe, DWORD* code) {
  const wchar_t* rest = GetCommandLineW();
  if (*rest == L'"') {
    ++rest;
    while (*rest && *rest != L'"') ++rest;
    if (*rest) ++rest;
  } else {
    while (*rest && *rest != L' ' && *rest != L'\t') ++rest;
  }
  std::wstring command = L"\"" + exe + L"\"" + rest;
  STARTUPINFOW startup{};
  startup.cb = sizeof startup;
  startup.dwFlags = STARTF_USESTDHANDLES;
  startup.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
  startup.hStdOutput = GetStdHandle(STD_OUTPUT_HANDLE);
  startup.hStdError = GetStdHandle(STD_ERROR_HANDLE);
  PROCESS_INFORMATION process{};
  if (!CreateProcessW(exe.c_str(), command.data(), nullptr, nullptr, TRUE, 0, nullptr, nullptr, &startup, &process)) return false;
  CloseHandle(process.hThread);
  WaitForSingleObject(process.hProcess, INFINITE);
  if (!GetExitCodeProcess(process.hProcess, code)) *code = 1;
  CloseHandle(process.hProcess);
  return true;
}

int play(int argc, wchar_t** argv) {
  boot_set_product(L"Blox7");
  boot_prepare();
  const blox7::Paths paths = blox7::resolve_paths();
  if (wcscmp(argv[1], L"--w32-run") != 0 && !blox7::named_for_boosters(paths.exe) && blox7::load_settings(paths).boosters) {
    const std::wstring booster = blox7::booster_exe(paths);
    DWORD code = 0;
    if (!booster.empty() && play_as(booster, &code)) return static_cast<int>(code);
  }
  if (wcscmp(argv[1], L"--w32-run") != 0) {
    wv2_vista_refresh();
    if (blox7::webview2_setup_wanted(paths)) wv2_setup_spawn(paths.exe.c_str(), 0);
  }
  const std::wstring error = blox7::install_runtime(paths, nullptr);
  if (!error.empty()) boot_fail(error.c_str(), 0);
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
    } else {
      args.emplace_back(argv[1]);  // links travel alone, a stray quote in one doesn't get to sneak options in
    }
  }
  std::vector<wchar_t*> raw;
  for (std::wstring& arg : args) raw.push_back(arg.data());
  raw.push_back(nullptr);
  const std::wstring bin = paths.runtime + L"\\bin\\";
  return boot_run(bin.c_str(), static_cast<int>(args.size()), raw.data());
}

}  // namespace

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int show) {
  SetErrorMode(GetErrorMode() | SEM_FAILCRITICALERRORS);
  int argc = 0;
  wchar_t** argv = CommandLineToArgvW(GetCommandLineW(), &argc);
  if (argv && argc >= 2 && wcscmp(argv[1], WV2_SETUP_SWITCH) == 0)
    return wv2_setup_run(argc >= 3 && wcscmp(argv[2], L"--now") == 0);
  if (argv && wants_play(argc, argv)) return play(argc, argv);
  if (argv && argc == 3 && wcscmp(argv[1], L"--render-ui") == 0) return blox7::render_ui(argv[2]);
  return blox7::run_launcher(instance, show);
}
