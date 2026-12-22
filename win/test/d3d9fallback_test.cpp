#include <d3d9.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cwchar>
#include <iterator>
#include <string>
#include <vector>

#include "../../include/direct3d9/card_caps.h"
#include "../blox7/blox7.h"
#include "forced_flags.h"
#include "in_vm.h"

extern "C" {
__declspec(dllexport) DWORD NvOptimusEnablement = 0;
__declspec(dllexport) int AmdPowerXpressRequestHighPerformance = 0;
}

namespace {

using blox7::Direct3D9Failure;
using blox7::Direct3D9Next;

int g_failures = 0;

void expect(bool ok, const std::string& what) {
  std::printf("%s  %s\n", ok ? "ok  " : "FAIL", what.c_str());
  if (!ok) ++g_failures;
}

const char* name(Direct3D9Next next) {
  switch (next) {
    case Direct3D9Next::kOpenGlEs: return "opengl es";
    case Direct3D9Next::kWarp: return "warp";
    case Direct3D9Next::kMessage: return "message";
  }
  return "?";
}

std::string narrow(const std::wstring& text) {
  std::string out;
  for (const wchar_t ch : text) out += ch < 128 ? static_cast<char>(ch) : '?';
  return out;
}

blox7::GraphicsCard card(bool driver, bool too_old) {
  blox7::GraphicsCard c;
  c.has_driver = driver;
  c.too_old = too_old;
  return c;
}

void records() {
  Direct3D9Failure f;
  const std::string runtime =
      "blox7 direct3d9 failure 1\npid: 4242\nkind: refused\ngpu: 10de:0391\ndriver: 6.14.11.9062\n"
      "reason: the graphics card lacks vertex stream offsets\n\nfree text\nkind: lost\n";
  expect(blox7::parse_direct3d9_failure(runtime, &f), "a runtime record parses");
  expect(f.pid == 4242 && f.kind == "refused" && f.gpu == "10de:0391" && f.driver == "6.14.11.9062" &&
             f.reason == "the graphics card lacks vertex stream offsets",
         "its fields, and nothing from after the blank line");
  const std::string core = "blox7 direct3d9 failure 1\r\npid: 9\r\nkind: terminate\r\ngpu: \r\ndriver: \r\n"
                           "reason: std::terminate in the Direct3D 9 core\r\n\r\nlast call: draw_all\r\n";
  expect(blox7::parse_direct3d9_failure(core, &f) && f.pid == 9 && f.kind == "terminate" && f.gpu.empty(),
         "a core record with CRLF lines and empty fields parses");
  expect(!blox7::parse_direct3d9_failure("Blox7 Direct3D 9 failure\r\nreason: terminate\r\n", &f),
         "the M0 stopgap text is not a record");
  expect(!blox7::parse_direct3d9_failure("blox7 direct3d9 failure 1\npid: 1\n", &f), "a record needs a kind");
  expect(!blox7::parse_direct3d9_failure("", &f), "an empty file is not a record");
}

void table() {
  struct Row {
    const char* kind;
    bool directx10, direct3d11;
    Direct3D9Next next;
  } rows[] = {
      {"refused", true, true, Direct3D9Next::kOpenGlEs},
      {"refused", true, false, Direct3D9Next::kOpenGlEs},
      {"refused", false, true, Direct3D9Next::kWarp},
      {"refused", false, false, Direct3D9Next::kMessage},
      {"bridge", false, true, Direct3D9Next::kWarp},
      {"create", true, true, Direct3D9Next::kOpenGlEs},
      {"losses", false, true, Direct3D9Next::kWarp},
      {"recreate", false, false, Direct3D9Next::kMessage},
      {"terminate", true, false, Direct3D9Next::kOpenGlEs},
      {"abort", false, true, Direct3D9Next::kWarp},
      {"crash", true, true, Direct3D9Next::kOpenGlEs},
      {"crash", false, true, Direct3D9Next::kWarp},
      {"shaders", false, true, Direct3D9Next::kWarp},
      {"build", true, true, Direct3D9Next::kOpenGlEs},
      {"unknown", false, true, Direct3D9Next::kWarp},
      {"lost", true, true, Direct3D9Next::kMessage},
      {"lost", false, true, Direct3D9Next::kMessage},
      {"memory", true, true, Direct3D9Next::kOpenGlEs},
      {"memory", false, true, Direct3D9Next::kMessage},
      {"memory", false, false, Direct3D9Next::kMessage},
  };
  for (const Row& row : rows) {
    const Direct3D9Next next = blox7::direct3d9_next(row.kind, row.directx10, row.direct3d11);
    expect(next == row.next, std::string(row.kind) + (row.directx10 ? ", a DirectX 10 card" : ", no DirectX 10 card") +
                                 (row.direct3d11 ? ", Direct3D 11 there" : ", no Direct3D 11") + ": " + name(next));
  }
  struct Lasts {
    const char* kind;
    bool window_seen, lasts;
  } lasts[] = {
      {"refused", false, true}, {"refused", true, true},    {"bridge", false, true},  {"create", true, true},
      {"terminate", false, true}, {"terminate", true, false}, {"abort", false, true},  {"abort", true, false},
      {"lost", false, false},   {"losses", false, false},   {"recreate", true, false}, {"crash", false, true},
      {"crash", true, false},   {"build", false, false},    {"shaders", false, false},
      {"unknown", false, false}, {"memory", false, false},  {"memory", true, false},
  };
  for (const Lasts& row : lasts)
    expect(blox7::direct3d9_failure_lasts(row.kind, row.window_seen) == row.lasts,
           std::string(row.kind) + (row.window_seen ? " after the window showed" : " before any window") +
               (row.lasts ? " is remembered" : " is not remembered"));
}

void messages() {
  Direct3D9Failure f;
  f.kind = "refused";
  f.reason = "the graphics card lacks shader model 3.0.";
  expect(narrow(blox7::direct3d9_message(f, false)) == "Direct3D 9 can't run Roblox here: this graphics card is too old.",
         "the reason is said once, with one full stop");
  expect(narrow(blox7::direct3d9_message(f, true)).find("Windows XP has no other renderer") != std::string::npos,
         "XP says it has nothing else");
  f.kind = "lost";
  expect(narrow(blox7::direct3d9_message(f, false)).find("locked") != std::string::npos, "lost says Windows was locked");
  struct Row {
    const char *kind, *reason, *message;
  } rows[] = {
      {"bridge", "Windows can't load b7d3d9.dll from the runtime folder",
       "Direct3D 9 can't run Roblox here: Windows can't load b7d3d9.dll from the runtime folder."},
      {"refused", "Direct3D 9 refused: the graphics card lacks shader model 3.0",
       "Direct3D 9 can't run Roblox here: this graphics card is too old."},
      {"refused", "the graphics card lacks the vertex formats the game uses (UBYTE4, SHORT2N, SHORT4N, FLOAT16)",
       "Direct3D 9 can't run Roblox here: this graphics card is too old."},
      {"refused",
       "Direct3D 9 refused: the graphics card only runs vertex shaders in software (mixed or software vertex processing)",
       "Direct3D 9 can't run Roblox here: this graphics card is too old."},
      {"refused", "Direct3D 9 refused: the graphics driver has no 3D acceleration",
       "Direct3D 9 can't run Roblox here: the graphics driver has no 3D."},
      {"refused", "Direct3D 9 refused: Direct3D 9 gave a reference or software device instead of the graphics card",
       "Direct3D 9 can't run Roblox here: the graphics driver has no 3D."},
      {"refused",
       "open_card: DeviceException: Cannot create device! in Maker::makeDevice at D:/some/where/Maker.cpp (line 739)",
       "Direct3D 9 can't run Roblox here: the graphics driver can't make a device."},
      {"build", "Direct3D 9 can't run on this Roblox build: no shader table for it (here: it is not there)",
       "Direct3D 9 can't run this version of Roblox yet."},
      {"refused", "Direct3D 9 sees no display adapter",
       "Direct3D 9 can't run Roblox here: the graphics driver has no 3D."},
      {"create",
       "Roblox couldn't start Direct3D 9: Direct3D 9 device creation failed: open_window (status -5): "
       "CreateDevice: out of memory (0x8876017c)",
       "Direct3D 9 can't run Roblox here: CreateDevice: out of memory (0x8876017c)."},
      {"losses", "the graphics device was lost for the fifth time within 60 seconds",
       "Direct3D 9 stopped: the graphics device was lost for the fifth time within 60 seconds."},
      {"recreate",
       "open_window (status -4): the device could not be built again in 10 s: building the device again failed: "
       "DeviceException: Cannot create device! in Maker::makeDevice at D:/x/Maker.cpp (line 739)",
       "Direct3D 9 stopped: the device could not be built again in 10 s: the graphics driver can't make a device."},
      {"crash", "exception 0xc0000005 reading 0x10 at nvd3dum.dll+0x1c0de on thread 4312", "Direct3D 9 crashed in nvd3dum.dll."},
      {"crash", "exception 0xc0000005 writing 0x0 at b7d3d9.dll+0xc1c5 on thread 32108", "Direct3D 9 crashed."},
      {"crash", "exception 0xe06d7363 at 0x7ffb1234 on thread 7", "Direct3D 9 crashed."},
      {"shaders", "no shader table for it (C:/x.b9sh: it is not there)",
       "Direct3D 9 couldn't prepare the shaders for this version of Roblox."},
      {"create", "the graphics driver did not finish making a device within 90 seconds",
       "Direct3D 9 can't run Roblox here: the graphics driver did not finish making a device within 90 seconds."},
      {"terminate", "unhandled exception: boom", "Direct3D 9 crashed."},
      {"abort", "abort() in the Direct3D 9 core", "Direct3D 9 crashed."},
      {"unknown", "it stopped without a failure record", "Direct3D 9 stopped without saying why."},
      {"refused", "", "Direct3D 9 stopped without saying why."},
      {"lost", "Windows shows the lock screen or a secure desktop, Direct3D 9 can't make a device yet",
       "Windows was locked while Direct3D 9 started. Start Roblox again."},
      {"memory", "the graphics card has no memory for a 4096x4096 texture of format 4 with 4 samples",
       "The graphics card ran out of memory. A lower quality or resolution needs less of it."},
  };
  for (const Row& row : rows) {
    f.kind = row.kind;
    f.reason = row.reason;
    const std::string message = narrow(blox7::direct3d9_message(f, false));
    expect(message == row.message, std::string(row.kind) + ": " + message);
  }
}

void forced() {
  struct Row {
    const char* flag;
    bool forced;
  } rows[] = {
      {"FFlagVideoCaptureSelfTest", true},
      {"FIntRenderForceVideoMemorySize", true},
      {"FFlagSomethingOfTheUsers", false},
  };
  for (const Row& row : rows)
    expect(blox7::forced_flag(row.flag) == row.forced,
           std::string(row.flag) + (row.forced ? " is forced for every renderer" : " is not a forced flag"));
  expect(std::none_of(kDirect3D9Pins.begin(), kDirect3D9Pins.end(), [](const PinnedFlag& pin) { return blox7::forced_flag(pin.name); }),
         "what Direct3D 9 pins is not forced for every renderer");
}

std::string read_file(const std::wstring& path) {
  std::string text;
  if (FILE* f = _wfopen(path.c_str(), L"rb")) {
    char buffer[4096];
    for (size_t n; (n = fread(buffer, 1, sizeof buffer, f)) > 0;) text.append(buffer, n);
    fclose(f);
  }
  return text;
}

void write_file(const std::wstring& path, const std::string& text) {
  if (FILE* f = _wfopen(path.c_str(), L"wb")) {
    fwrite(text.data(), 1, text.size(), f);
    fclose(f);
  }
}

std::string value(const std::string& json, const char* name) {
  const std::string key = std::string("\"") + name + "\": ";
  const size_t at = json.find(key);
  if (at == std::string::npos) return "absent";
  const size_t from = at + key.size();
  return json.substr(from, json.find_first_of(",\r\n", from) - from);
}

const PinnedFlag* pin_like(bool (*fits)(const std::string& raw)) {
  for (const PinnedFlag& pin : kDirect3D9Pins)
    if (fits(pin.raw)) return &pin;
  return nullptr;
}

void own_pins(const wchar_t* leave_to, const char* label, bool by_env) {
  const PinnedFlag* const off = pin_like([](const std::string& raw) { return raw == "\"False\""; });
  const PinnedFlag* const number = pin_like([](const std::string& raw) { return raw[0] != '"' && raw != "9"; });
  const PinnedFlag* const empty = pin_like([](const std::string& raw) { return raw == "\"\""; });
  if (!off || !number || !empty) {
    expect(kDirect3D9Pins.empty(), "without Direct3D 9 there is nothing to pin");
    return;
  }
  wchar_t temp[MAX_PATH];
  GetTempPathW(MAX_PATH, temp);
  blox7::Paths paths;
  paths.data = std::wstring(temp) + L"blox7-d3d9-pins-" + std::to_wstring(GetCurrentProcessId());
  paths.home = paths.data + L"\\home";
  const std::wstring config = paths.data + L"\\root\\.config\\blox7";
  for (const std::wstring& dir : {paths.data, paths.home, paths.data + L"\\root", paths.data + L"\\root\\.config", config})
    CreateDirectoryW(dir.c_str(), nullptr);
  const std::wstring file = config + L"\\fflags.json";
  const std::wstring ledger = config + L"\\fflags-owned.tsv";
  DeleteFileW(ledger.c_str());
  write_file(file, std::string("{\n  \"") + off->name + "\": \"True\",\n  \"" + number->name +
                       "\": 9,\n  \"FFlagSomethingOfTheUsers\": \"True\"\n}\n");
  SetEnvironmentVariableW(L"BLOX7_GRAPHICS_BACKEND", by_env ? L"direct3d9" : nullptr);
  blox7::Settings direct3d9;
  direct3d9.backend = by_env ? leave_to : L"direct3d9";
  blox7::own_flags(paths, direct3d9);
  blox7::own_flags(paths, direct3d9);
  std::string json = read_file(file);
  expect(std::all_of(kDirect3D9Pins.begin(), kDirect3D9Pins.end(), [&](const PinnedFlag& pin) { return value(json, pin.name) == pin.raw; }),
         std::string("Direct3D 9 owns its pins in fflags.json, twice in a row, before ") + label);
  expect(value(json, "FFlagSomethingOfTheUsers") == "\"True\"", "the user's other flag is left alone in Direct3D 9 mode");
  bool owned = false, replaced = false, empty_owned = false;
  for (const blox7::FastFlag& flag : blox7::load_fast_flags(paths)) {
    if (narrow(flag.name) == off->name) {
      owned = flag.managed && flag.owner == L"Direct3D 9";
      replaced = flag.replaced;
    }
    if (narrow(flag.name) == empty->name) empty_owned = flag.managed && flag.owner == L"Direct3D 9" && !flag.replaced;
  }
  expect(owned && replaced, "the flag editor shows it owned by Direct3D 9, the user's value kept aside");
  expect(empty_owned, "an empty value is owned by Direct3D 9 like the others");
  blox7::Settings other = direct3d9;
  other.backend = by_env ? L"direct3d9" : leave_to;
  if (by_env) SetEnvironmentVariableW(L"BLOX7_GRAPHICS_BACKEND", leave_to);
  blox7::own_flags(paths, other);
  SetEnvironmentVariableW(L"BLOX7_GRAPHICS_BACKEND", nullptr);
  json = read_file(file);
  expect(value(json, off->name) == "\"True\"" && value(json, number->name) == "9",
         std::string("a user value survives Direct3D 9 -> ") + label);
  expect(std::all_of(kDirect3D9Pins.begin(), kDirect3D9Pins.end(),
                     [&](const PinnedFlag& pin) { return &pin == off || &pin == number || value(json, pin.name) == "absent"; }),
         std::string("pins the user never had are gone again on ") + label);
  expect(value(json, "FFlagSomethingOfTheUsers") == "\"True\"" && read_file(ledger).find("\tdirect3d9\t") == std::string::npos,
         std::string("the ledger lets go of every pin on ") + label);
  DeleteFileW(file.c_str());
  DeleteFileW(ledger.c_str());
  for (const std::wstring& dir : {config, paths.data + L"\\root\\.config", paths.data + L"\\root", paths.home, paths.data})
    RemoveDirectoryW(dir.c_str());
}

void cards() {
  expect(!blox7::every_card_lacks_directx10({}, true), "no card listed: not a DirectX 9 PC");
  expect(blox7::every_card_lacks_directx10({card(true, true)}, true), "one old card");
  expect(blox7::every_card_lacks_directx10({card(true, true), card(true, true)}, true), "two old cards");
  expect(!blox7::every_card_lacks_directx10({card(true, true), card(true, false)}, true), "one DirectX 10 card is enough");
  expect(!blox7::every_card_lacks_directx10({card(false, false)}, true), "a card without a driver gets the driver message");
  expect(blox7::every_card_lacks_directx10({card(true, false)}, false), "without dxgi.dll (XP) no card has DirectX 10");
  expect(!blox7::every_card_lacks_directx10({card(false, false)}, false), "XP without a driver still asks for one");
}

constexpr char kCrash[] =
    "blox7 direct3d9 failure 1\npid: 4321\nkind: crash\ngpu: 10de:2c59\ndriver: 32.0.15.9191\n"
    "reason: exception 0xc0000005 writing 0x0 at b7d3d9.dll+0xc1c5 on thread 32108\n\n"
    "exit code: 0xC0000005\nlast call: draw_all\nlast hresult: 0x00000000\nin call: 1\n"
    "thread: 32108, calling thread: 32108, device thread: 30700\nsession: 0, frame: 0, lost reason: 0\n"
    "last error: \nlog:\nlast call: a log line, not the breadcrumb\n";

void log_lines() {
  Direct3D9Failure f;
  expect(blox7::parse_direct3d9_failure(kCrash, &f) && f.detail.rfind("exit code: 0xC0000005\n", 0) == 0,
         "the record's detail after the blank line is kept");
  const std::vector<std::string> want = {
      "[d3d9] crash: exception 0xc0000005 writing 0x0 at b7d3d9.dll+0xc1c5 on thread 32108",
      "[d3d9] last call: draw_all",
      "[d3d9] last hresult: 0x00000000",
      "[d3d9] in call: 1",
      "[d3d9] thread: 32108, calling thread: 32108, device thread: 30700",
      "[d3d9] session: 0, frame: 0, lost reason: 0"};
  const std::vector<std::string> lines =
      blox7::direct3d9_log_lines(f, {"[d3d9] previous run (pid 9): in call: 1", "[d3d9] Direct3D 9 on adapter 0 of 1"});
  expect(lines == want, "a crash record gives its reason and breadcrumb, a previous run's equal line does not count: " +
                            std::to_string(lines.size()) + " lines");
  expect(blox7::direct3d9_log_lines(f, want).empty(), "lines already in the session log are not added again");
  Direct3D9Failure refused;
  refused.kind = "refused";
  refused.reason = "the graphics card lacks shader model 3.0";
  refused.detail = "log:\nDirect3D 9 on adapter 0 of 1\n";
  expect(blox7::direct3d9_log_lines(refused, {"[d3d9] the graphics card lacks shader model 3.0, exiting with code 0xD3D9"})
             .empty(),
         "a refusal the runtime already printed adds nothing");
}

bool exists(const std::wstring& path) { return GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES; }

size_t count(const std::string& text, const std::string& part) {
  size_t n = 0;
  for (size_t at = text.find(part); at != std::string::npos; at = text.find(part, at + part.size())) n++;
  return n;
}

void remove_tree(const std::wstring& dir) {
  WIN32_FIND_DATAW found;
  HANDLE search = FindFirstFileW((dir + L"\\*").c_str(), &found);
  if (search != INVALID_HANDLE_VALUE) {
    do {
      const std::wstring name = found.cFileName;
      if (name == L"." || name == L"..") continue;
      if (found.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) remove_tree(dir + L"\\" + name);
      else DeleteFileW((dir + L"\\" + name).c_str());
    } while (FindNextFileW(search, &found));
    FindClose(search);
  }
  RemoveDirectoryW(dir.c_str());
}

std::wstring state_dir(const blox7::Paths& paths) { return paths.data + L"\\root\\.local\\state\\blox7"; }

std::wstring session_file(const blox7::Paths& paths, DWORD pid, const char* text) {
  Sleep(30);
  const std::wstring log = state_dir(paths) + L"\\logs\\sessions\\run-" + std::to_wstring(pid) + L".log";
  write_file(log, text);
  return log;
}

void show_records() {
  const bool alone = blox7::os_info().xp() && !blox7::opengl_es_known();
  const std::string too_old = std::string("Direct3D 9 can't run Roblox here: this graphics card is too old.") + (alone ? " Windows XP has no other renderer." : "");
  wchar_t temp[MAX_PATH];
  GetTempPathW(MAX_PATH, temp);
  blox7::Paths paths;
  paths.data = std::wstring(temp) + L"blox7-d3d9-show-" + std::to_wstring(GetCurrentProcessId());
  paths.home = paths.data + L"\\home";
  remove_tree(paths.data);
  std::wstring dir = paths.data;
  CreateDirectoryW(dir.c_str(), nullptr);
  CreateDirectoryW(paths.home.c_str(), nullptr);
  for (const wchar_t* part : {L"\\root", L"\\.local", L"\\state", L"\\blox7", L"\\logs", L"\\sessions"})
    CreateDirectoryW((dir += part).c_str(), nullptr);
  const std::wstring record = state_dir(paths) + L"\\d3d9-failure.txt";
  FILETIME launched{};
  GetSystemTimeAsFileTime(&launched);

  const std::wstring log =
      session_file(paths, 4321, "+0.010s blox7 session\n+0.200s   [d3d9] Direct3D 9 on adapter 0 of 1\n");
  write_file(record, kCrash);
  expect(blox7::direct3d9_crashed(paths, 4321) && !blox7::direct3d9_crashed(paths, 1234), "a crash record is known by its process");
  std::wstring crashed;
  expect(blox7::show_direct3d9_record(paths, 4321, launched, &crashed) && narrow(crashed) == "Direct3D 9 crashed.",
         "a crash exit with a record from that run is shown: " + narrow(crashed));
  const std::string text = read_file(log);
  expect(count(text, "\n[d3d9] crash: exception 0xc0000005 writing 0x0 at b7d3d9.dll+0xc1c5 on thread 32108\n") == 1 &&
             count(text, "\n[d3d9] last call: draw_all\n") == 1 &&
             count(text, "\n[d3d9] session: 0, frame: 0, lost reason: 0\n") == 1 && count(text, "\n[d3d9] ") == 6,
         "reason with module and offset, last call and breadcrumb land in that run's session log, once");
  expect(!exists(record), "the record is gone once shown, so the next start has nothing to repeat");
  expect(!blox7::show_direct3d9_record(paths, 4321, launched) && read_file(log) == text && !blox7::direct3d9_crashed(paths, 4321),
         "a crash exit without a record adds nothing");
  std::string earlier = kCrash;
  earlier.replace(earlier.find("pid: 4321"), 9, "pid: 1234");
  write_file(record, earlier);
  expect(!blox7::show_direct3d9_record(paths, 4321, launched) && read_file(log) == text && exists(record),
         "a record an earlier run left is not this run's, it waits for the next Direct3D 9 start");
  DeleteFileW(record.c_str());

  const std::wstring refused_log = session_file(
      paths, 4322, "+0.010s blox7 session\n+0.900s   [d3d9] the graphics card lacks shader model 3.0, exiting with code 0xD3D9\n");
  const std::string refused_text = read_file(refused_log);
  write_file(record, "blox7 direct3d9 failure 1\npid: 4322\nkind: refused\ngpu: \ndriver: \n"
                     "reason: the graphics card lacks shader model 3.0\n\nlog:\nDirect3D 9 on adapter 0 of 1\n");
  std::wstring message;
  const Direct3D9Next next = blox7::direct3d9_after_exit(paths, 4322, false, launched, &message);
  expect(narrow(message) == too_old && (alone ? next == Direct3D9Next::kMessage : blox7::no_directx10_card() || next == Direct3D9Next::kOpenGlEs),
         std::string("an exit with 0xD3D9 decides as before: ") + name(next));
  expect(read_file(refused_log) == refused_text && !exists(record),
         "its reason is in the session log already, so nothing is added, and the record is read once");

  const std::wstring cap_log = session_file(paths, 4325, "+0.010s blox7 session\n");
  write_file(record, "blox7 direct3d9 failure 1\npid: 4325\nkind: refused\ngpu: \ndriver: \n"
                     "reason: Direct3D 9 refused: the graphics card lacks vertex texture fetch from 32-bit float textures\n\n");
  blox7::direct3d9_after_exit(paths, 4325, false, launched, &message);
  expect(narrow(message) == too_old &&
             read_file(cap_log).find("the graphics card lacks vertex texture fetch from 32-bit float textures") != std::string::npos,
         "the message says the card is too old, the session log says what it lacks");

  const std::wstring core_log = session_file(paths, 4323, "+0.010s blox7 session\n");
  write_file(record, "blox7 direct3d9 failure 1\npid: 4323\nkind: terminate\ngpu: \ndriver: \n"
                     "reason: unhandled exception: boom\n\nexit code: 0xD3D9\nlast call: end_frame\n"
                     "last hresult: 0x88760868\nin call: 1\nthread: 7, calling thread: 7, device thread: 8\n"
                     "session: 2, frame: 4021, lost reason: 0\nlog:\nsomething\n");
  blox7::direct3d9_after_exit(paths, 4323, true, launched, &message);
  const std::string core_text = read_file(core_log);
  expect(count(core_text, "\n[d3d9] terminate: unhandled exception: boom\n") == 1 &&
             count(core_text, "\n[d3d9] last hresult: 0x88760868\n") == 1 && count(core_text, "\n[d3d9] ") == 6,
         "a core record the session log missed is added once on 0xD3D9 too");
  remove_tree(paths.data);
  expect(!exists(paths.data), "the scratch folder is gone");
}

blox7::GraphicsCard pci(unsigned vendor, unsigned device, const wchar_t* version) {
  blox7::GraphicsCard c = card(true, false);
  c.vendor = vendor;
  c.device = device;
  c.version = version;
  return c;
}

void then_and_now() {
  const blox7::GraphicsCard nvidia = pci(0x10de, 0x2c59, L"32.0.15.9191"), nvidia_new = pci(0x10de, 0x2c59, L"32.0.16.1047"),
                            intel = pci(0x8086, 0x7d67, L"32.0.101.6078"), intel_new = pci(0x8086, 0x7d67, L"32.0.101.6299"),
                            radeon = pci(0x1002, 0x9588, L"8.970.100.9001"), bare = pci(0x1002, 0x9588, L"");
  struct Row {
    const char* what;
    const char* gpu;
    std::vector<blox7::GraphicsCard> then, now;
    bool held;
  } rows[] = {
      {"the same card and driver", "10de:2c59", {nvidia, intel}, {nvidia, intel}, true},
      {"the card's driver changed", "10de:2c59", {nvidia, intel}, {nvidia_new, intel}, false},
      {"the card changed", "10de:2c59", {nvidia}, {radeon}, false},
      {"the card is gone, the other one stays", "10de:2c59", {nvidia, intel}, {intel}, false},
      {"only the other card's driver changed", "10de:2c59", {nvidia, intel}, {nvidia, intel_new}, true},
      {"no card in the record, nothing changed", "", {nvidia, intel}, {intel, nvidia}, true},
      {"no card in the record, one driver changed", "", {nvidia, intel}, {nvidia, intel_new}, false},
      {"no card in the record, the card changed", "", {nvidia}, {radeon}, false},
      {"no card in the record, a card was added", "", {nvidia}, {nvidia, radeon}, false},
      {"no card in the record, the card got its driver", "", {bare}, {radeon}, false},
      {"a card Windows doesn't list, nothing changed", "1414:008c", {nvidia}, {nvidia}, true},
      {"a card Windows doesn't list, the driver changed", "1414:008c", {nvidia}, {nvidia_new}, false},
      {"Windows listed no card then", "", {}, {nvidia}, false},
      {"Windows lists no card then or now", "", {}, {}, false},
  };
  for (const Row& row : rows)
    expect(blox7::direct3d9_same_cards(blox7::direct3d9_cards(row.then, row.gpu), row.gpu, row.now) == row.held,
           std::string(row.what) + (row.held ? ": still held back" : ": Direct3D 9 gets another try"));
  expect(blox7::direct3d9_cards({nvidia, intel}, "") == "10de:2c59 32.0.15.9191, 8086:7d67 32.0.101.6078" &&
             blox7::direct3d9_cards({nvidia, intel}, "8086:7d67") == "8086:7d67 32.0.101.6078" &&
             blox7::direct3d9_cards({bare}, "") == "1002:9588",
         "what is remembered: the named card, or all of them, with their driver versions");
}

struct Remembered {
  blox7::Paths paths;
  std::wstring ini;
  FILETIME launched{};

  Remembered() {
    wchar_t temp[MAX_PATH];
    GetTempPathW(MAX_PATH, temp);
    paths.data = std::wstring(temp) + L"blox7-d3d9-held-" + std::to_wstring(GetCurrentProcessId());
    paths.home = paths.data + L"\\home";
    paths.exe = paths.home + L"\\Blox7.exe";
    ini = paths.home + L"\\launcher.ini";
    remove_tree(paths.data);
    for (const wchar_t* dir : {L"", L"\\home", L"\\root", L"\\root\\.config", L"\\root\\.config\\blox7", L"\\root\\.local",
                               L"\\root\\.local\\state", L"\\root\\.local\\state\\blox7", L"\\root\\.local\\share",
                               L"\\root\\.local\\share\\blox7"})
      CreateDirectoryW((paths.data + dir).c_str(), nullptr);
    write_file(paths.data + L"\\root\\.config\\blox7\\config.yaml", "graphics:\n  backend: direct3d9\n");
    write_file(paths.data + L"\\root\\.local\\share\\blox7\\current.json", "{\"elf_build_id\": \"b058394e9f1c8a45\"}\n");
    GetSystemTimeAsFileTime(&launched);
  }
  ~Remembered() { remove_tree(paths.data); }

  void fail(const std::string& gpu, const std::string& driver) {
    write_file(state_dir(paths) + L"\\d3d9-failure.txt", "blox7 direct3d9 failure 1\npid: 77\nkind: refused\ngpu: " + gpu +
                                                              "\ndriver: " + driver + "\nreason: Cannot create device!\n\n");
    std::wstring message;
    blox7::direct3d9_after_exit(paths, 77, false, launched, &message);
  }
  std::string saved(const std::string& key) {
    const std::string text = "\n" + read_file(ini);
    const size_t at = text.find("\n" + key + "=");
    if (at == std::string::npos) return {};
    const size_t from = at + key.size() + 2;
    return text.substr(from, text.find('\n', from) - from);
  }
  void save(const std::string& key, const std::string& value) {
    std::string text = read_file(ini);
    const size_t at = ("\n" + text).find("\n" + key + "=");
    if (at != std::string::npos) text.erase(at, text.find('\n', at) + 1 - at);
    write_file(ini, text + key + "=" + value + "\n");
  }
  std::string next_start() {
    SetEnvironmentVariableW(L"BLOX7_GRAPHICS_BACKEND", nullptr);
    blox7::apply_launch_settings(paths, false);
    wchar_t backend[32] = L"";
    GetEnvironmentVariableW(L"BLOX7_GRAPHICS_BACKEND", backend, 32);
    SetEnvironmentVariableW(L"BLOX7_GRAPHICS_BACKEND", nullptr);
    return backend[0] ? narrow(backend) : "direct3d9";
  }
};

void other_build() {
  Remembered run;
  run.fail("", "");
  const std::string build = run.saved("d3d9_failed_build"), blox7 = narrow(blox7::payload_id());
  const auto held = [&run] { return !blox7::direct3d9_held_back(run.paths).empty(); };
  expect(build == blox7 + " b058394e9f1c8a45" && held(), "a failure is remembered with Blox7's build and Roblox's, and held back with both: " + build);
  run.save("d3d9_failed_build", "0123456789abcdef b058394e9f1c8a45");
  expect(!held(), "after an update of Blox7 it is tried again");
  run.save("d3d9_failed_build", blox7 + " 1f8b6cc6597d6ae4");
  expect(!held(), "after an update of Roblox too");
  run.save("d3d9_failed_build", "b058394e9f1c8a45");
  expect(!held(), "and when only Roblox's build was written down");
  std::string ini = read_file(run.ini);
  const size_t at = ini.find("d3d9_failed_build=");
  ini.erase(at, ini.find('\n', at) + 1 - at);
  write_file(run.ini, ini);
  expect(ini.find("d3d9_failed_kind=") != std::string::npos && !held(), "and when no build was written down at all");
}

void good_run() {
  Remembered run;
  run.fail("", "");
  const bool alone = blox7::without_direct3d9(blox7::launch_settings(blox7::load_settings(run.paths), blox7::vulkan_installed())).backend == L"direct3d9";
  blox7::direct3d9_worked(run.paths);
  expect(run.saved("d3d9_failed_kind").empty() == alone && (read_file(run.ini).find("d3d9_failed_") == std::string::npos) == alone,
         alone ? "nothing else to run on: a run that went well lets go of the failure" : "a run that went well ran on something else, the failure stays remembered");
}

void held_back() {
  const std::vector<blox7::GraphicsCard> here = blox7::graphics_cards();
  if (here.empty() || blox7::no_directx10_card()) {
    std::printf("      this PC has no DirectX 10 card, the rows about holding Direct3D 9 back need one\n");
    return;
  }
  Remembered run;
  expect(run.next_start() == "direct3d9", "Direct3D 9 is saved and nothing is remembered: it starts");
  run.fail("", "");
  const std::string all = blox7::direct3d9_cards(here, "");
  expect(run.saved("d3d9_failed_cards") == all && run.saved("d3d9_failed_gpu").empty(),
         "a refusal that names no card is remembered with the cards Windows lists: " + all);
  expect(run.next_start() == "opengl", "with the same cards the next start is OpenGL ES");
  run.save("d3d9_failed_cards", all + "0");
  expect(run.next_start() == "direct3d9", "with another driver version Direct3D 9 starts again");
  run.save("d3d9_failed_cards", "1002:9588 8.970.100.9001");
  expect(run.next_start() == "direct3d9", "with another card it does too");
  run.fail("ffff:ffff", "");
  expect(run.saved("d3d9_failed_cards") == all && run.saved("d3d9_failed_gpu").empty(),
         "a card picked in the settings isn't one Direct3D 9 named, it comes without a driver");
  char id[16];
  std::snprintf(id, sizeof id, "%04x:%04x", here[0].vendor, here[0].device);
  run.fail(id, "6.14.10.6925");
  const std::string named = blox7::direct3d9_cards(here, id);
  expect(run.saved("d3d9_failed_gpu") == id && run.saved("d3d9_failed_cards") == named && run.next_start() == "opengl",
         "a named card is held by the version Windows lists for it, Direct3D 9 may count differently: " + named);
  write_file(run.ini, "d3d9_failed_build=" + blox7::roblox_build(run.paths) +
                          "\nd3d9_failed_kind=refused\nd3d9_failed_reason=open_card: Cannot create device!\n");
  expect(run.next_start() == "direct3d9", "a failure remembered without any card, as 21bd9942 did, holds nothing back");
}

bool own_registry(void (*rows)(Remembered*), Remembered* run) {
  const std::wstring name = L"Software\\blox7-d3d9-test-" + std::to_wstring(GetCurrentProcessId());
  HKEY own = nullptr, real = nullptr;
  if (RegCreateKeyExW(HKEY_CURRENT_USER, name.c_str(), 0, nullptr, REG_OPTION_VOLATILE, KEY_ALL_ACCESS, nullptr, &own,
                      nullptr) != ERROR_SUCCESS)
    return false;
  const bool apart = RegOverridePredefKey(HKEY_CURRENT_USER, own) == ERROR_SUCCESS &&
                     RegOpenKeyExW(HKEY_CURRENT_USER, L"Software", 0, KEY_READ, &real) != ERROR_SUCCESS;
  if (apart) rows(run);
  if (real) RegCloseKey(real);
  RegOverridePredefKey(HKEY_CURRENT_USER, nullptr);
  RegCloseKey(own);
  RegDeleteTreeW(HKEY_CURRENT_USER, name.c_str());
  return apart;
}

void picked_rows(Remembered* run) {
  blox7::Settings settings = blox7::load_settings(run->paths);
  settings.backend = L"opengl";
  settings.window_title = L"another title";
  blox7::save_settings(run->paths, settings);
  settings.backend = L"direct3d9";
  blox7::save_settings(run->paths, settings);
  expect(blox7::load_settings(run->paths).window_title == L"another title" && run->next_start() == "opengl",
         "saving the settings without touching the renderer keeps Direct3D 9 held back");
  settings.renderer_picked = true;
  blox7::save_settings(run->paths, settings);
  expect(!blox7::load_settings(run->paths).renderer_picked && read_file(run->ini).find("d3d9_failed_") == std::string::npos,
         "picking the renderer by hand forgets the failure, once");
  expect(run->next_start() == "direct3d9", "Direct3D 9 picked again by hand: the next start is a real try");
  run->fail("", "");
  expect(run->next_start() == "opengl", "it fails again: held back again, one try for one pick");
}

void picked() {
  if (blox7::graphics_cards().empty() || blox7::no_directx10_card()) return;
  Remembered run;
  run.fail("", "");
  expect(run.next_start() == "opengl", "Direct3D 9 failed and is held back");
  expect(own_registry(picked_rows, &run), "the settings were saved with a registry of the test's own");
  SetEnvironmentVariableW(L"BLOX7_GRAPHICS_BACKEND", L"direct3d9");
  blox7::apply_launch_settings(run.paths, false);
  wchar_t backend[32] = L"";
  GetEnvironmentVariableW(L"BLOX7_GRAPHICS_BACKEND", backend, 32);
  SetEnvironmentVariableW(L"BLOX7_GRAPHICS_BACKEND", nullptr);
  expect(std::wstring(backend) == L"direct3d9", "BLOX7_GRAPHICS_BACKEND=direct3d9 starts it even while it is held back");
}

std::wstring variable(const wchar_t* name) {
  wchar_t value[64] = L"";
  GetEnvironmentVariableW(name, value, 64);
  return value;
}

void warp_stays() {
  Remembered run;
  write_file(run.paths.data + L"\\root\\.config\\blox7\\config.yaml", "graphics:\n  backend: opengl\n");
  write_file(run.ini, "angle=on\n");
  expect(blox7::load_settings(run.paths).angle, "ANGLE is saved as the renderer");
  SetEnvironmentVariableW(L"BLOX7_GRAPHICS_BACKEND", L"opengl");
  SetEnvironmentVariableW(L"BLOX7_ANGLE", L"warp");
  blox7::apply_launch_settings(run.paths, false);
  expect(variable(L"BLOX7_ANGLE") == L"warp", "a start the launcher sends to WARP stays there with ANGLE saved");
  SetEnvironmentVariableW(L"BLOX7_ANGLE", nullptr);
  blox7::apply_launch_settings(run.paths, false);
  expect(variable(L"BLOX7_ANGLE") == L"on", "any other start uses what is saved");
  SetEnvironmentVariableW(L"BLOX7_ANGLE", nullptr);
  SetEnvironmentVariableW(L"BLOX7_GRAPHICS_BACKEND", nullptr);
}

void only_direct3d9() {
  static const struct {
    const char *backend, *angle;
    const wchar_t *forced, *forced_angle;
  } asks[] = {{"direct-vulkan", "", nullptr, nullptr}, {"opengl", "", nullptr, nullptr}, {"opengl", "on", nullptr, nullptr},
              {"opengl", "warp", nullptr, nullptr},    {"auto", "", nullptr, nullptr},   {"banana", "", nullptr, nullptr},
              {"direct3d9", "", L"direct-vulkan", nullptr}, {"direct3d9", "", L"opengl", nullptr},
              {"direct3d9", "", L"opengl", L"warp"},   {"opengl", "", nullptr, L"on"}};
  for (const auto& ask : asks) {
    Remembered run;
    write_file(run.paths.data + L"\\root\\.config\\blox7\\config.yaml", std::string("graphics:\n  backend: ") + ask.backend + "\n");
    write_file(run.ini, std::string("angle=") + ask.angle + "\n");
    SetEnvironmentVariableW(L"BLOX7_GRAPHICS_BACKEND", ask.forced);
    SetEnvironmentVariableW(L"BLOX7_ANGLE", ask.forced_angle);
    blox7::apply_launch_settings(run.paths, true);
    const std::string json = read_file(run.paths.data + L"\\root\\.config\\blox7\\fflags.json");
    const bool pinned = std::all_of(kDirect3D9Pins.begin(), kDirect3D9Pins.end(), [&](const PinnedFlag& pin) { return value(json, pin.name) == pin.raw; });
    expect(variable(L"BLOX7_GRAPHICS_BACKEND") == L"direct3d9" && variable(L"BLOX7_ANGLE") == L"off" && pinned,
           std::string("windows xp stays on Direct3D 9 when asked for ") + ask.backend + (*ask.angle ? std::string(" with angle ") + ask.angle : "") +
               (ask.forced ? ", variable " + narrow(ask.forced) : "") + (ask.forced_angle ? ", variable angle " + narrow(ask.forced_angle) : ""));
    SetEnvironmentVariableW(L"BLOX7_GRAPHICS_BACKEND", nullptr);
    SetEnvironmentVariableW(L"BLOX7_ANGLE", nullptr);
  }
}

void second_functions() {
  const auto at = [](unsigned vendor, unsigned device, DWORD bus, DWORD address, bool too_old) {
    blox7::GraphicsCard c = pci(vendor, device, L"8.15.10.1930");
    c.bus = bus;
    c.address = address;
    c.too_old = too_old;
    return c;
  };
  const auto left = [](std::vector<blox7::GraphicsCard> cards) {
    blox7::drop_second_functions(&cards);
    return cards;
  };
  const std::vector<blox7::GraphicsCard> laptop = left({at(0x8086, 0x27a6, 0, 0x20001, false), at(0x8086, 0x27a2, 0, 0x20000, true)});
  expect(laptop.size() == 1 && laptop[0].device == 0x27a2 && blox7::every_card_lacks_directx10(laptop, true),
         "the second function of an old Intel chip is not another card, so WARP is known to be the way out");
  const std::vector<blox7::GraphicsCard> radeon = left({at(0x1002, 0x71c5, 1, 0, true), at(0x1002, 0x71e5, 1, 1, false)});
  expect(radeon.size() == 1 && radeon[0].device == 0x71c5, "the \"Secondary\" of a Radeon X1000 isn't either");
  expect(left({at(0x8086, 0x27a2, 0, 0x20000, true), at(0x10de, 0x0391, 1, 0, true), at(0x10de, 0x0391, 2, 0, true)}).size() == 3,
         "real cards on their own bus all stay");
  expect(left({at(0x1414, 0x008e, 7, 3, false)}).size() == 1, "a lone card with a function number stays");
}

void cards_are_remembered() {
  std::vector<blox7::GraphicsCard> cards = {pci(0x10de, 0x0391, L"9.18.13.908"), pci(0x8086, 0x7d67, L"32.0.101.6078"),
                                            pci(0x10de, 0x0391, L"9.18.13.908")};
  cards[0].too_old = cards[2].too_old = true;
  expect(blox7::cards_without_directx10(cards) == "10de:0391", "the cards without DirectX 10, each once");
  std::vector<blox7::GraphicsCard> later = {pci(0x8086, 0x7d67, L"32.0.101.6078"), pci(0x10de, 0x0391, L"9.18.13.908")};
  blox7::recall_cards_without_directx10(&later, "10de:0391");
  expect(!later[0].too_old && later[1].too_old, "they are told apart again from the note");
  blox7::recall_cards_without_directx10(&later, "");
  expect(!later[0].too_old && !later[1].too_old, "an empty note means every card has it");

  Remembered run;
  const std::vector<blox7::GraphicsCard> asked = blox7::graphics_cards();
  const std::string missing = blox7::cards_without_directx10(asked);
  const auto told = [&](const std::vector<blox7::GraphicsCard>& found) { return blox7::cards_without_directx10(found); };
  expect(told(blox7::remembered_cards(run.paths)) == missing && run.saved("directx10_cards") == blox7::direct3d9_cards(asked, "") &&
             run.saved("directx10_missing") == missing,
         "the first start asks the drivers and writes the answer down: \"" + missing + "\"");
  if (asked.empty()) return;
  char id[16];
  std::snprintf(id, sizeof id, "%04x:%04x", asked[0].vendor, asked[0].device);
  run.save("directx10_missing", id);
  expect(told(blox7::remembered_cards(run.paths)) == id, "the next start reads it and asks nobody");
  run.save("directx10_cards", run.saved("directx10_cards") + "0");
  expect(told(blox7::remembered_cards(run.paths)) == missing && run.saved("directx10_missing") == missing,
         "with another driver version it asks again");
}

std::string flags_of(Remembered* run, const blox7::Settings& settings) {
  const std::wstring config = run->paths.data + L"\\root\\.config\\blox7\\";
  DeleteFileW((config + L"fflags.json").c_str());
  DeleteFileW((config + L"fflags-owned.tsv").c_str());
  blox7::own_flags(run->paths, settings);
  return read_file(config + L"fflags.json");
}

std::string variables() {
  std::string text;
  wchar_t* const all = GetEnvironmentStringsW();
  for (const wchar_t* at = all; *at; at += std::wcslen(at) + 1)
    if (std::wcsncmp(at, L"BLOX7_", 6) == 0 || std::wcsncmp(at, L"VK_", 3) == 0) text += narrow(at) + "\n";
  FreeEnvironmentStringsW(all);
  return text;
}

void not_included() {
  Remembered run;
  expect(blox7::graphics_backend(run.paths) == L"Vulkan" && blox7::load_settings(run.paths).backend == blox7::Settings().backend,
         "without Direct3D 9 a config that asks for it counts as one that asks for nothing");
  for (const bool vulkan_driver : {true, false}) {
    SetEnvironmentVariableW(L"BLOX7_GRAPHICS_BACKEND", nullptr);
    blox7::apply_launch_settings(run.paths, vulkan_driver);
    const std::wstring backend = variable(L"BLOX7_GRAPHICS_BACKEND");
    expect(backend == (vulkan_driver ? L"direct-vulkan" : L"opengl"),
           std::string(vulkan_driver ? "with" : "without") + " a Vulkan driver the game is told to run on " + narrow(backend));
  }
  blox7::Settings asked;
  asked.backend = L"direct3d9";
  SetEnvironmentVariableW(L"BLOX7_GRAPHICS_BACKEND", nullptr);
  expect(!blox7::runs_direct3d9(asked) && !blox7::direct3d9_chosen(run.paths), "nothing chooses it");
  expect(flags_of(&run, asked).find("direct3d9") == std::string::npos && kDirect3D9Pins.empty(), "and nothing is pinned for it");
  expect(blox7::graphics_trouble({card(true, true)}).find(L"try WARP in Settings") != std::wstring::npos, "an old card is sent to WARP");
}

void as_on_gles() {
  Remembered run;
  int alike = 0, presets = 0;
  std::string odd;
  for (const blox7::PresetChoice& preset : blox7::preset_choices()) {
    blox7::Settings settings;
    settings.quality = preset.id;
    settings.advanced = {{"msaa", "4"}, {"shadows", "half"}, {"future", "on"}, {"ssao", "off"}, {"terrain", "high"}};
    settings.backend = L"opengl";
    const std::string gles = flags_of(&run, settings);
    settings.backend = L"direct3d9";
    std::string direct3d9 = flags_of(&run, settings);
    settings.backend = L"direct-vulkan";
    const std::string vulkan = flags_of(&run, settings);
    size_t pinned = 0;
    for (const PinnedFlag& pin : kDirect3D9Pins) {
      const size_t at = direct3d9.find(std::string("  \"") + pin.name + "\"");
      if (at == std::string::npos) continue;
      direct3d9.erase(at, direct3d9.find('\n', at) + 1 - at);
      pinned++;
    }
    const auto lines = [](std::string text) {
      for (size_t at; (at = text.find(",\n")) != std::string::npos;) text.erase(at, 1);
      return text;
    };
    presets++;
    if (pinned == std::size(kDirect3D9Pins) && lines(direct3d9) == lines(gles) && vulkan != gles) alike++;
    else odd += " " + narrow(preset.id);
  }
  expect(presets >= 7 && alike == presets, "every preset, with advanced options on top, sets the flags it sets on OpenGL ES plus the " +
                                               std::to_string(std::size(kDirect3D9Pins)) + " pins" + (odd.empty() ? "" : ", but not" + odd));

  const std::string ini = "effects=vivid\nfx_fxaa=1\nshader=C:\\nowhere\\look.frag\ntextures=compressed\nadv_ssao=off\n"
                          "adv_future=on\nquality=ultra\nrefresh_rate=60\ngpu=";
  const std::wstring yaml = run.paths.data + L"\\root\\.config\\blox7\\config.yaml";
  std::string seen[3];
  const char* const backends[] = {"opengl", "direct3d9", "direct-vulkan"};
  for (int i = 0; i < 3; i++) {
    write_file(run.ini, ini + "8086:7d67\n");
    write_file(yaml, std::string("graphics:\n  backend: ") + backends[i] + "\n");
    SetEnvironmentVariableW(L"BLOX7_GRAPHICS_BACKEND", nullptr);
    blox7::apply_launch_settings(run.paths, true);
    seen[i] = variables();
  }
  const auto effects = [](const std::string& text) {
    const size_t at = text.find("BLOX7_POST_FX=");
    return at == std::string::npos ? std::string() : text.substr(at, text.find('\n', at) + 1 - at);
  };
  expect(effects(seen[0]).empty() && !effects(seen[1]).empty() && effects(seen[1]) == effects(seen[2]),
         "effects and FXAA reach Direct3D 9 as they reach Vulkan, OpenGL ES gets none: " + effects(seen[1]));
  seen[1].erase(seen[1].find(effects(seen[1])), effects(seen[1]).size());
  expect(seen[1] == seen[0] && seen[1].find("BLOX7_CLIENT_SETTINGS_PATCHES_JSON=") == std::string::npos,
         "a custom shader that is gone, compressed textures and no ambient occlusion reach the runtime as on OpenGL ES");
  expect(seen[2].find("BLOX7_POST_FX=") != std::string::npos && seen[2].find("BLOX7_CLIENT_SETTINGS_PATCHES_JSON=") != std::string::npos,
         "on Vulkan the same settings do turn on");
  write_file(yaml, "graphics:\n  backend: direct3d9\n");
  blox7::apply_launch_settings(run.paths, true);
  expect(variables().find("BLOX7_VULKAN_DEVICE=8086:7d67\n") != std::string::npos && NvOptimusEnablement == 0 &&
             variables().find("BLOX7_FULLSCREEN_REFRESH=60\n") != std::string::npos,
         "the picked card goes to the core by its id, an Intel one lets go of NVIDIA's");
  write_file(run.ini, ini + "10de:2c59\n");
  blox7::apply_launch_settings(run.paths, true);
  expect(variables().find("BLOX7_VULKAN_DEVICE=10de:2c59\n") != std::string::npos && NvOptimusEnablement == 1,
         "an NVIDIA one asks for it");
  write_file(run.ini, "");
  blox7::apply_launch_settings(run.paths, true);
}

int adapters(const wchar_t* key) {
  HKEY own = nullptr;
  if (RegOpenKeyExW(HKEY_CURRENT_USER, key, 0, KEY_ALL_ACCESS, &own) != ERROR_SUCCESS ||
      RegOverridePredefKey(HKEY_CURRENT_USER, own) != ERROR_SUCCESS)
    return 0;
  using Create = IDirect3D9*(WINAPI*)(UINT);
  const auto create = reinterpret_cast<Create>(
      reinterpret_cast<void*>(GetProcAddress(LoadLibraryW(L"d3d9.dll"), "Direct3DCreate9")));
  IDirect3D9* d3d = create ? create(D3D_SDK_VERSION) : nullptr;
  const auto found = blox7::parse_direct3d9_adapters(d3d ? blox7::direct3d9_adapters(d3d) : std::string());
  return found.empty() ? 0 : static_cast<int>(found[0].vendor << 16 | found[0].device);
}

void picked_card() {
  const std::vector<blox7::GpuChoice> cards = blox7::gpu_choices();
  wchar_t self[MAX_PATH];
  GetModuleFileNameW(nullptr, self, MAX_PATH);
  Remembered run;
  run.paths.exe = self;
  const std::wstring name = L"Software\\blox7-d3d9-card-" + std::to_wstring(GetCurrentProcessId());
  int moved = 0;
  std::string seen;
  for (const blox7::GpuChoice& card : cards) {
    HKEY own = nullptr, sub = nullptr;
    RegCreateKeyExW(HKEY_CURRENT_USER, name.c_str(), 0, nullptr, REG_OPTION_VOLATILE, KEY_ALL_ACCESS, nullptr, &own, nullptr);
    RegCreateKeyExW(own, L"Software\\Microsoft\\DirectX\\UserGpuPreferences", 0, nullptr, REG_OPTION_VOLATILE, KEY_ALL_ACCESS,
                    nullptr, &sub, nullptr);
    RegCloseKey(sub);
    if (RegOverridePredefKey(HKEY_CURRENT_USER, own) == ERROR_SUCCESS) {
      blox7::Settings settings;
      settings.backend = L"direct3d9";
      settings.gpu = card.id;
      blox7::save_settings(run.paths, settings);
      RegOverridePredefKey(HKEY_CURRENT_USER, nullptr);
      std::wstring command = L"\"" + std::wstring(self) + L"\" --adapters \"" + name + L"\"";
      STARTUPINFOW startup{};
      startup.cb = sizeof startup;
      PROCESS_INFORMATION process{};
      DWORD code = 0;
      if (CreateProcessW(self, command.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &startup, &process)) {
        WaitForSingleObject(process.hProcess, 30000);
        GetExitCodeProcess(process.hProcess, &code);
        CloseHandle(process.hThread);
        CloseHandle(process.hProcess);
      }
      char id[16];
      std::snprintf(id, sizeof id, "%04lx:%04lx", code >> 16, code & 0xFFFF);
      seen += (seen.empty() ? "" : ", ") + narrow(card.id) + " gives " + id;
      moved += narrow(card.id) == id;
    }
    RegCloseKey(own);
    RegDeleteTreeW(HKEY_CURRENT_USER, name.c_str());
  }
  if (cards.size() < 2) std::printf("      one card here, the row about picking another one needs two\n");
  else expect(moved == static_cast<int>(cards.size()), "Direct3D 9 starts on the card picked in the settings: " + seen);
}

class EmulatedCards final : public IDirect3D9 {
 public:
  struct Card {
    DWORD vendor = 0x10de, device = 0x0391;
    bool driver = true, float_vertex_textures = true;
    D3DCAPS9 caps{};
    Card() {
      caps.DevCaps = D3DDEVCAPS_HWTRANSFORMANDLIGHT;
      caps.VertexShaderVersion = D3DVS_VERSION(3, 0);
      caps.PixelShaderVersion = D3DPS_VERSION(3, 0);
      caps.DeclTypes = D3DDTCAPS_UBYTE4 | D3DDTCAPS_UBYTE4N | D3DDTCAPS_SHORT2N | D3DDTCAPS_SHORT4N | D3DDTCAPS_FLOAT16_2 |
                       D3DDTCAPS_FLOAT16_4;
      caps.MaxVertexIndex = 0xFFFFF;
      caps.PrimitiveMiscCaps = D3DPMISCCAPS_SEPARATEALPHABLEND;
      caps.DevCaps2 = D3DDEVCAPS2_STREAMOFFSET;
    }
  };
  explicit EmulatedCards(std::vector<Card> cards) : cards_(std::move(cards)) {}

  HRESULT WINAPI QueryInterface(REFIID, void**) noexcept override { return E_NOINTERFACE; }
  ULONG WINAPI AddRef() noexcept override { return 1; }
  ULONG WINAPI Release() noexcept override { return 1; }
  HRESULT WINAPI RegisterSoftwareDevice(void*) noexcept override { return D3DERR_INVALIDCALL; }
  UINT WINAPI GetAdapterCount() noexcept override { return static_cast<UINT>(cards_.size()); }
  HRESULT WINAPI GetAdapterIdentifier(UINT i, DWORD, D3DADAPTER_IDENTIFIER9* id) noexcept override {
    id->VendorId = cards_[i].vendor;
    id->DeviceId = cards_[i].device;
    return D3D_OK;
  }
  UINT WINAPI GetAdapterModeCount(UINT, D3DFORMAT) noexcept override { return 1; }
  HRESULT WINAPI EnumAdapterModes(UINT, D3DFORMAT, UINT, D3DDISPLAYMODE*) noexcept override { return D3DERR_INVALIDCALL; }
  HRESULT WINAPI GetAdapterDisplayMode(UINT, D3DDISPLAYMODE* mode) noexcept override {
    mode->Format = D3DFMT_X8R8G8B8;
    return D3D_OK;
  }
  HRESULT WINAPI CheckDeviceType(UINT, D3DDEVTYPE, D3DFORMAT, D3DFORMAT, BOOL) noexcept override { return D3D_OK; }
  HRESULT WINAPI CheckDeviceFormat(UINT i, D3DDEVTYPE type, D3DFORMAT display, DWORD usage, D3DRESOURCETYPE,
                                   D3DFORMAT format) noexcept override {
    const bool asked = type == D3DDEVTYPE_HAL && display == D3DFMT_X8R8G8B8 && usage == D3DUSAGE_QUERY_VERTEXTEXTURE &&
                       format == D3DFMT_A32B32G32R32F;
    return asked && cards_[i].float_vertex_textures ? D3D_OK : D3DERR_NOTAVAILABLE;
  }
  HRESULT WINAPI CheckDeviceMultiSampleType(UINT, D3DDEVTYPE, D3DFORMAT, BOOL, D3DMULTISAMPLE_TYPE, DWORD*) noexcept override {
    return D3DERR_NOTAVAILABLE;
  }
  HRESULT WINAPI CheckDepthStencilMatch(UINT, D3DDEVTYPE, D3DFORMAT, D3DFORMAT, D3DFORMAT) noexcept override { return D3D_OK; }
  HRESULT WINAPI CheckDeviceFormatConversion(UINT, D3DDEVTYPE, D3DFORMAT, D3DFORMAT) noexcept override { return D3D_OK; }
  HRESULT WINAPI GetDeviceCaps(UINT i, D3DDEVTYPE, D3DCAPS9* caps) noexcept override {
    if (!cards_[i].driver) return D3DERR_NOTAVAILABLE;
    *caps = cards_[i].caps;
    return D3D_OK;
  }
  HMONITOR WINAPI GetAdapterMonitor(UINT) noexcept override { return nullptr; }
  HRESULT WINAPI CreateDevice(UINT, D3DDEVTYPE, HWND, DWORD, D3DPRESENT_PARAMETERS*, IDirect3DDevice9**) noexcept override {
    devices_made++;
    return D3DERR_NOTAVAILABLE;
  }

  int devices_made = 0;

 private:
  std::vector<Card> cards_;
};

std::string trouble_of(const std::vector<EmulatedCards::Card>& cards, const wchar_t* gpu) {
  EmulatedCards d3d(cards);
  const blox7::Direct3D9Support support{true, true, blox7::parse_direct3d9_adapters(blox7::direct3d9_adapters(&d3d))};
  return d3d.devices_made ? "a device was made" : narrow(blox7::direct3d9_trouble(support, gpu));
}

uint32_t missing_bit(const EmulatedCards::Card& card) {
  EmulatedCards d3d({card});
  const auto adapters = blox7::parse_direct3d9_adapters(blox7::direct3d9_adapters(&d3d));
  const b9::RequiredFeature* missing = adapters[0].driver ? b9::FirstMissing(adapters[0].features) : nullptr;
  return missing ? missing->bit : 0;
}

void probe() {
  using Card = EmulatedCards::Card;
  const std::string too_old = "this graphics card is too old", no_3d = "the graphics driver has no 3D";
  struct Row {
    const char* what;
    uint32_t bit;
    void (*lacks)(Card*);
  } rows[] = {
      {"a card with everything", 0, [](Card*) {}},
      {"vertex shaders run on the processor", B9_FEATURE_HAL_HWVP, [](Card* c) { c->caps.DevCaps = 0; }},
      {"pixel shaders 2.0", B9_FEATURE_SM3, [](Card* c) { c->caps.PixelShaderVersion = D3DPS_VERSION(2, 0); }},
      {"vertex shaders 2.0", B9_FEATURE_SM3, [](Card* c) { c->caps.VertexShaderVersion = D3DVS_VERSION(2, 0); }},
      {"no vertex texture fetch", B9_FEATURE_VTF_A32F, [](Card* c) { c->float_vertex_textures = false; }},
      {"no FLOAT16_4 vertices", B9_FEATURE_DECL_TYPES, [](Card* c) { c->caps.DeclTypes &= ~D3DDTCAPS_FLOAT16_4; }},
      {"16-bit indices", B9_FEATURE_INDEX32, [](Card* c) { c->caps.MaxVertexIndex = 0xFFFF; }},
      {"power of two textures", B9_FEATURE_NPOT, [](Card* c) { c->caps.TextureCaps = D3DPTEXTURECAPS_POW2; }},
      {"other sizes only without mips", 0,
       [](Card* c) { c->caps.TextureCaps = D3DPTEXTURECAPS_POW2 | D3DPTEXTURECAPS_NONPOW2CONDITIONAL; }},
      {"one blend for colour and alpha", B9_FEATURE_SEPARATE_ALPHA, [](Card* c) { c->caps.PrimitiveMiscCaps = 0; }},
      {"no stream offsets", B9_FEATURE_STREAM_OFFSET, [](Card* c) { c->caps.DevCaps2 = 0; }},
  };
  for (const Row& row : rows) {
    Card card;
    row.lacks(&card);
    const std::string trouble = trouble_of({card}, L"");
    expect(trouble == (row.bit ? too_old : "") && missing_bit(card) == row.bit,
           std::string(row.what) + ": Direct3D 9" + (trouble.empty() ? " is fine" : " (" + trouble + ")"));
  }
  Card off;
  off.driver = false;
  expect(trouble_of({off}, L"") == no_3d, "3D is off: Direct3D 9 (" + trouble_of({off}, L"") + ")");
  Card weak, strong;
  weak.vendor = 0x8086;
  weak.device = 0x27a2;
  weak.caps.DevCaps = 0;
  expect(trouble_of({weak, strong}, L"") == too_old && trouble_of({weak, strong}, L"10de:0391").empty() &&
             trouble_of({strong, weak}, L"8086:27a2") == too_old &&
             trouble_of({strong, weak}, L"1002:9588").empty(),
         "the picked card decides, or the first one when Direct3D 9 doesn't list it, as in the core");
  expect(blox7::direct3d9_trouble({}, L"").empty() && narrow(blox7::direct3d9_trouble({true, false, {}}, L"")) == no_3d &&
             narrow(blox7::direct3d9_trouble({true, true, {}}, L"")) == no_3d,
         "not asked yet, a driver that crashed or hung, and no Direct3D 9 at all");
  const blox7::Direct3D9Support nobody = blox7::direct3d9_support(L"C:\\nowhere\\Blox7.exe");
  expect(!nobody.asked && blox7::direct3d9_trouble(nobody, L"").empty(), "a check that can't start gives no reason");
}

int show(char** argv) {
  blox7::Paths paths;
  paths.data = blox7::widen(argv[2]);
  paths.home = paths.data + L"\\home";
  ULARGE_INTEGER at;
  at.QuadPart = (std::strtoull(argv[4], nullptr, 10) + 11644473600ULL) * 10000000ULL;
  const FILETIME launched{at.LowPart, at.HighPart};
  const bool shown = blox7::show_direct3d9_record(paths, static_cast<DWORD>(std::strtoul(argv[3], nullptr, 10)), launched);
  std::printf("%s\n", shown ? "shown" : "nothing to show");
  return shown ? 0 : 1;
}

}  // namespace

int main(int argc, char** argv) {
  if (argc == 5 && std::strcmp(argv[1], "--show") == 0) return show(argv);
  if (!in_vm()) {
    std::printf("runs only inside a VMware machine, it asks the graphics cards for their Direct3D 9 abilities\n");
    return 3;
  }
  if (argc == 3 && std::strcmp(argv[1], "--adapters") == 0) return adapters(blox7::widen(argv[2]).c_str());
  records();
  table();
  messages();
  forced();
  const bool only = kDirect3D9Included && blox7::os_info().xp() && !blox7::opengl_es_known();
  if (only) {
    only_direct3d9();
  } else {
    own_pins(L"opengl", "OpenGL ES", false);
    own_pins(L"direct-vulkan", "Vulkan", false);
    own_pins(L"opengl", "a fallback run forced to OpenGL ES", true);
  }
  cards();
  log_lines();
  show_records();
  then_and_now();
  if (kDirect3D9Included) {
    other_build();
    good_run();
    held_back();
    picked();
  }
  if (!only) warp_stays();
  second_functions();
  cards_are_remembered();
  if (!kDirect3D9Included) not_included();
  else if (!only) as_on_gles();
  picked_card();
  probe();
  std::printf("%s\n", g_failures == 0 ? "ok" : "FAILED");
  return g_failures == 0 ? 0 : 1;
}
