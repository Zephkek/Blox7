#include <windows.h>

#include <cstring>

#include "blox7.h"

namespace blox7 {
namespace {

constexpr DWORD kPatienceMs = 10000;
constexpr int kMajorVersion = 0x2091, kMinorVersion = 0x2092, kProfile = 0x9126, kEsProfile = 4;
constexpr unsigned kVersion = 0x1F02;

bool draws_opengl_es3(HDC dc) {
  HMODULE gl = system_library(L"opengl32.dll");
  using Create = HGLRC(WINAPI*)(HDC);
  using CreateWith = HGLRC(WINAPI*)(HDC, HGLRC, const int*);
  using MakeCurrent = BOOL(WINAPI*)(HDC, HGLRC);
  using Find = PROC(WINAPI*)(LPCSTR);
  using GetText = const char*(WINAPI*)(unsigned);
  const auto call = [gl](const char* name) { return gl ? reinterpret_cast<void*>(GetProcAddress(gl, name)) : nullptr; };
  const auto create = reinterpret_cast<Create>(call("wglCreateContext"));
  const auto make_current = reinterpret_cast<MakeCurrent>(call("wglMakeCurrent"));
  const auto find = reinterpret_cast<Find>(call("wglGetProcAddress"));
  const auto text = reinterpret_cast<GetText>(call("glGetString"));
  PIXELFORMATDESCRIPTOR format{};
  format.nSize = sizeof format;
  format.nVersion = 1;
  format.dwFlags = PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER;
  format.cColorBits = 32;
  format.cAlphaBits = 8;
  format.cDepthBits = 24;
  format.cStencilBits = 8;
  const int chosen = create && make_current && find && text ? ChoosePixelFormat(dc, &format) : 0;
  if (!chosen || !SetPixelFormat(dc, chosen, &format)) return false;
  const HGLRC plain = create(dc);
  if (!plain || !make_current(dc, plain)) return false;
  const auto create_with = reinterpret_cast<CreateWith>(reinterpret_cast<void*>(find("wglCreateContextAttribsARB")));
  const int wanted[] = {kMajorVersion, 3, kMinorVersion, 0, kProfile, kEsProfile, 0};
  const HGLRC es = create_with ? create_with(dc, nullptr, wanted) : nullptr;
  if (!es || !make_current(dc, es)) return false;
  const char* version = text(kVersion);
  return version && std::strncmp(version, "OpenGL ES ", 10) == 0 && version[10] > '2';
}

}  // namespace

int opengl_check() {
  SetErrorMode(GetErrorMode() | SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
  WNDCLASSW wc{};
  wc.style = CS_OWNDC;
  wc.lpfnWndProc = DefWindowProcW;
  wc.hInstance = GetModuleHandleW(nullptr);
  wc.lpszClassName = L"Blox7.OpenGL";
  RegisterClassW(&wc);
  HWND hwnd = CreateWindowExW(0, wc.lpszClassName, L"", WS_POPUP, 0, 0, 16, 16, nullptr, nullptr, wc.hInstance, nullptr);
  return hwnd && draws_opengl_es3(GetDC(hwnd)) ? 0 : 1;
}

bool opengl_es3_driver(const std::wstring& exe) {
  STARTUPINFOW startup{};
  startup.cb = sizeof startup;
  startup.dwFlags = STARTF_FORCEOFFFEEDBACK;
  PROCESS_INFORMATION process{};
  std::wstring command = L"\"" + exe + L"\" --opengl-check";
  if (!CreateProcessW(exe.c_str(), command.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &startup, &process)) return false;
  DWORD code = 1;
  if (WaitForSingleObject(process.hProcess, kPatienceMs) == WAIT_OBJECT_0) GetExitCodeProcess(process.hProcess, &code);
  else TerminateProcess(process.hProcess, 1);
  CloseHandle(process.hThread);
  CloseHandle(process.hProcess);
  return code == 0;
}

}  // namespace blox7
