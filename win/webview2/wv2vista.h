#pragma once

struct wv2_vista_patch {
  const wchar_t* module;
  unsigned offset;
  const char* from;
  const char* to;
};

static const struct wv2_vista_patch wv2_vista_patches[] = {
    {L"dual_engine_adapter_x64.dll", 3622698, "KERNEL32.dll", "kernel7.dll"},
    {L"dwritemin.dll", 1857200, "KERNEL32.dll", "kernel7.dll"},
    {L"EBWebView\\x64\\EmbeddedBrowserWebView.dll", 4457126, "SHELL32.dll", "shell7.dll"},
    {L"EBWebView\\x64\\EmbeddedBrowserWebView.dll", 4457138, "USER32.dll", "user7.dll"},
    {L"EBWebView\\x64\\EmbeddedBrowserWebView.dll", 4465548, "KERNEL32.dll", "kernel7.dll"},
    {L"learning_tools.dll", 1759732, "KERNEL32.dll", "kernel7.dll"},
    {L"libsmartscreenn.dll", 2743140, "KERNEL32.dll", "kernel7.dll"},
    {L"mojo_core.dll", 1594902, "KERNEL32.dll", "kernel7.dll"},
    {L"msedge.dll", 227062026, "USER32.dll", "user7.dll"},
    {L"msedge.dll", 227062037, "SHELL32.dll", "shell7.dll"},
    {L"msedge.dll", 227062136, "MFPlat.DLL", "mfplt7.dll"},
    {L"msedge.dll", 227062204, "Secur32.dll", "secur7.dll"},
    {L"msedge.dll", 227062416, "POWRPROF.dll", "power7.dll"},
    {L"msedge.dll", 227062476, "credui.dll", "cred7.dll"},
    {L"msedge.dll", 227062487, "CFGMGR32.dll", "cfgmgr7.dll"},
    {L"msedge.dll", 227062557, "MF.dll", "m7.dll"},
    {L"msedge.dll", 227062564, "MFReadWrite.dll", "mfread7.dll"},
    {L"msedge.dll", 227082634, "KERNEL32.dll", "kernel7.dll"},
    {L"msedge_elf.dll", 1242028, "KERNEL32.dll", "kernel7.dll"},
    {L"msedgewebview2.exe", 3341253, "KERNEL32.dll", "kernel7.dll"},
    {L"mspdf.dll", 9577488, "KERNEL32.dll", "kernel7.dll"},
    {L"notification_helper.exe", 1258905, "KERNEL32.dll", "kernel7.dll"},
    {L"oneds.dll", 3038910, "KERNEL32.dll", "kernel7.dll"},
    {L"telclient.dll", 2067250, "KERNEL32.dll", "kernel7.dll"},
    {L"vccorlib140.dll", 263880, "KERNEL32.dll", "kernel7.dll"},
    {L"vk_swiftshader.dll", 3978610, "KERNEL32.dll", "kernel7.dll"},
    {L"WidevineCdm\\_platform_specific\\win_x64\\widevinecdm.dll", 12209458, "KERNEL32.dll", "kernel7.dll"},
};

struct wv2_vista_shim {
  const wchar_t* folder;
  const wchar_t* name;
};

static const struct wv2_vista_shim wv2_vista_shims[] = {
    {L"", L"b7vista.dll"},
    {L"", L"cfgmgr7.dll"},
    {L"", L"cred7.dll"},
    {L"", L"kernel7.dll"},
    {L"", L"m7.dll"},
    {L"", L"mfplt7.dll"},
    {L"", L"mfread7.dll"},
    {L"", L"power7.dll"},
    {L"", L"secur7.dll"},
    {L"", L"shell7.dll"},
    {L"", L"user7.dll"},
    {L"EBWebView\\x64", L"b7vista.dll"},
    {L"EBWebView\\x64", L"kernel7.dll"},
    {L"EBWebView\\x64", L"shell7.dll"},
    {L"EBWebView\\x64", L"user7.dll"},
    {L"WidevineCdm\\_platform_specific\\win_x64", L"b7vista.dll"},
    {L"WidevineCdm\\_platform_specific\\win_x64", L"kernel7.dll"},
};

struct wv2_vista_hook {
  const wchar_t* module;
  unsigned offset;
  const char* dll;
  const char* function;
};

static const struct wv2_vista_hook wv2_vista_thread_hook = {
    L"msedgewebview2.exe", 3306128, "kernel32.dll", "BaseThreadInitThunk"};
