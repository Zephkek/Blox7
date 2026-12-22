#include <fcntl.h>
#include <unistd.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#include "runtime/d3d9_checks.h"
#include "runtime/d3d9_failure.h"

namespace {

using blox7::runtime::Direct3D9Failure;

int g_failures = 0;

void Expect(bool ok, const std::string& what) {
  std::printf("%s  %s\n", ok ? "ok  " : "FAIL", what.c_str());
  if (!ok) ++g_failures;
}

std::string Read(const std::filesystem::path& path) {
  std::ifstream in(path, std::ios::binary);
  return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

bool TempLeft(const std::filesystem::path& dir) {
  std::error_code error;
  for (const auto& entry : std::filesystem::directory_iterator(dir, error)) {
    const std::string name = entry.path().filename().string();
    if (name.size() > 4 && name.compare(name.size() - 4, 4, ".tmp") == 0) return true;
  }
  return false;
}

void RoundTrip() {
  Direct3D9Failure failure;
  failure.pid = 4242;
  failure.kind = "Refused";
  failure.gpu = "10de:2c59";
  failure.driver = "32.0.15.9191";
  failure.reason = "  the graphics card lacks\r\nshader model 3.0\t ";
  failure.detail = "last call: open_card\nlog:\nvideo memory 16003 MB";
  const std::string text = blox7::runtime::FormatDirect3D9Failure(failure);
  Expect(text.rfind("blox7 direct3d9 failure 1\npid: 4242\nkind: refused\n", 0) == 0, "header, pid and kind come first");
  Direct3D9Failure back;
  Expect(blox7::runtime::ParseDirect3D9Failure(text, &back), "the record parses back");
  Expect(back.pid == 4242 && back.kind == "refused" && back.gpu == "10de:2c59" && back.driver == "32.0.15.9191",
         "pid, kind, gpu and driver survive");
  Expect(back.reason == "the graphics card lacks  shader model 3.0", "the reason is one line: " + back.reason);
  Expect(back.detail == failure.detail + "\n", "the detail after the blank line survives");
  Direct3D9Failure odd;
  odd.kind = "Lost Device!";
  Direct3D9Failure odd_back;
  Expect(blox7::runtime::ParseDirect3D9Failure(blox7::runtime::FormatDirect3D9Failure(odd), &odd_back) &&
             odd_back.kind == "lostdevice",
         "a kind keeps only lowercase letters, digits and dashes: " + odd_back.kind);
  Direct3D9Failure empty;
  Expect(blox7::runtime::ParseDirect3D9Failure(blox7::runtime::FormatDirect3D9Failure(empty), &odd_back) &&
             odd_back.kind == "unknown",
         "an empty kind is written as unknown");
}

void CoreRecord() {
  const std::string core =
      "blox7 direct3d9 failure 1\r\npid: 77\r\nkind: recreate\r\ngpu: 8086:3e92\r\ndriver: 31.0.101.2111\r\n"
      "reason: the graphics card did not finish a frame within 5000 ms, for the second time in this run\r\n\r\n"
      "exit code: 0xD3D9\r\nkind: not this one\r\n";
  Direct3D9Failure failure;
  Expect(blox7::runtime::ParseDirect3D9Failure(core, &failure), "a record with CRLF lines from the core parses");
  Expect(failure.pid == 77 && failure.kind == "recreate" && failure.gpu == "8086:3e92" &&
             failure.reason.find("5000 ms") != std::string::npos,
         "core fields read, the detail's own kind line is not taken");
  Expect(!blox7::runtime::ParseDirect3D9Failure("Blox7 Direct3D 9 failure\r\nreason: terminate\r\n", &failure),
         "the M0 stopgap format is not a record");
  Expect(!blox7::runtime::ParseDirect3D9Failure("blox7 direct3d9 failure 1\npid: 5\nreason: x\n", &failure),
         "a record without a kind is refused");
  Expect(!blox7::runtime::ParseDirect3D9Failure("", &failure), "an empty file is not a record");
}

void Lines() {
  const std::string long_reason(500, 'x');
  Expect(blox7::runtime::Direct3D9FailureLine(long_reason, 400).size() == 400, "reasons stop at 400 bytes");
  std::string utf8(399, 'a');
  utf8 += "\xC3\xA9tat";
  const std::string cut = blox7::runtime::Direct3D9FailureLine(utf8, 400);
  Expect(cut.size() == 399, "a cut never splits a UTF-8 character: " + std::to_string(cut.size()) + " bytes");
  Expect(blox7::runtime::Direct3D9FailureLine("\n\t \r", 400).empty(), "only control characters give an empty line");
}

void Files() {
  const std::filesystem::path dir = std::filesystem::path("/tmp") / ("d3d9failure-" + std::to_string(getpid()));
  std::error_code error;
  std::filesystem::remove_all(dir, error);
  const std::filesystem::path record = dir / "state" / "d3d9-failure.txt";
  Direct3D9Failure failure;
  failure.pid = 9;
  failure.kind = "bridge";
  failure.reason = "b7d3d9.dll has no open_card";
  std::string why;
  Expect(blox7::runtime::WriteDirect3D9Failure(record, failure, &why), "a record is written, folders made: " + why);
  Direct3D9Failure back;
  Expect(blox7::runtime::ParseDirect3D9Failure(Read(record), &back) && back.reason == failure.reason,
         "the written file parses");
  Expect(!TempLeft(record.parent_path()), "no temp file is left next to the record");

  std::ofstream(record) << "old record of an earlier run\n";
  blox7::runtime::ConfigureDirect3D9Failure(record, "1002:6798");
  Expect(!std::filesystem::exists(record), "configuring removes a record an earlier run left");
  Expect(blox7::runtime::Direct3D9FailurePath() == record, "the configured path is the one records go to");
  Expect(blox7::runtime::RecordDirect3D9Failure("create", "Roblox couldn't start Direct3D 9: CreateDevice failed",
                                                "first detail"),
         "the first record of the run is written");
  blox7::runtime::SetDirect3D9FailureAdapter("10de:2c59", "32.0.15.9191");
  Expect(!blox7::runtime::RecordDirect3D9Failure("losses", "a later failure"), "a second record does not replace it");
  Expect(blox7::runtime::ParseDirect3D9Failure(Read(record), &back) && back.kind == "create" &&
             back.gpu == "1002:6798" && back.pid == static_cast<long>(getpid()) &&
             back.detail == "first detail\n",
         "the first record stays, with this pid and the GPU choice it started with");
  Expect(!TempLeft(record.parent_path()), "still no temp file");
  std::filesystem::remove_all(dir, error);
}

constexpr char kCrashRecord[] =
    "blox7 direct3d9 failure 1\npid: 31324\nkind: crash\ngpu: 10de:2c59\ndriver: 32.0.15.9191\n"
    "reason: exception 0xc0000005 writing 0x0 at b7d3d9.dll+0xc1c5 on thread 32108\n\n"
    "exit code: 0xC0000005\nlast call: draw_all\nlast hresult: 0x00000000\nin call: 1\n"
    "thread: 32108, calling thread: 32108, device thread: 30700\nsession: 0, frame: 0, lost reason: 0\n"
    "last error: \nadapter: NVIDIA GeForce RTX 5080 Laptop GPU (10de:2c59), driver nvldumdx.dll 32.0.15.9191\n"
    "log:\nlast call: a log line, not the breadcrumb\ncrash: exception 0xc0000005 writing 0x0\n";

void LogLines() {
  Direct3D9Failure failure;
  Expect(blox7::runtime::ParseDirect3D9Failure(kCrashRecord, &failure), "the core's crash record parses");
  const std::vector<std::string> want = {
      "crash: exception 0xc0000005 writing 0x0 at b7d3d9.dll+0xc1c5 on thread 32108",
      "last call: draw_all",
      "last hresult: 0x00000000",
      "in call: 1",
      "thread: 32108, calling thread: 32108, device thread: 30700",
      "session: 0, frame: 0, lost reason: 0"};
  const std::vector<std::string> lines = blox7::runtime::Direct3D9FailureLogLines(failure);
  Expect(lines == want, "a crash record shows its reason with module and offset, then the breadcrumb, nothing from its log: " +
                            std::to_string(lines.size()) + " lines");
  Direct3D9Failure refused;
  refused.kind = "refused";
  refused.reason = "the graphics card lacks shader model 3.0";
  refused.detail = "log:\nlast call: open_card\n";
  Expect(blox7::runtime::Direct3D9FailureLogLines(refused) ==
             std::vector<std::string>{"refused: the graphics card lacks shader model 3.0"},
         "a start record without a breadcrumb shows only its reason");
}

void Previous() {
  const std::filesystem::path dir = std::filesystem::path("/tmp") / ("d3d9previous-" + std::to_string(getpid()));
  std::error_code error;
  std::filesystem::remove_all(dir, error);
  std::filesystem::create_directories(dir, error);
  const std::filesystem::path record = dir / "d3d9-failure.txt";
  const std::filesystem::path captured = dir / "stdout.txt";
  std::ofstream(record, std::ios::binary) << kCrashRecord;
  std::fflush(stdout);
  const int saved = dup(STDOUT_FILENO);
  const int file = open(captured.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644);
  const bool redirected = saved >= 0 && file >= 0 && dup2(file, STDOUT_FILENO) == STDOUT_FILENO;
  if (file >= 0) close(file);
  blox7::runtime::ConfigureDirect3D9Failure(record, "");
  std::fflush(stdout);
  if (saved >= 0) {
    dup2(saved, STDOUT_FILENO);
    close(saved);
  }
  const std::string shown = Read(captured);
  Expect(redirected && shown.rfind("  [d3d9] previous run (pid 31324): crash: exception 0xc0000005 writing 0x0 at "
                                   "b7d3d9.dll+0xc1c5 on thread 32108\n",
                                   0) == 0,
         "a record an earlier run left is shown first, marked as the previous run: " + shown.substr(0, shown.find('\n')));
  Expect(shown.find("  [d3d9] previous run (pid 31324): last call: draw_all\n") != std::string::npos &&
             shown.find("  [d3d9] previous run (pid 31324): session: 0, frame: 0, lost reason: 0\n") != std::string::npos &&
             std::count(shown.begin(), shown.end(), '\n') == 6,
         "with its breadcrumb, six lines in all: " + std::to_string(std::count(shown.begin(), shown.end(), '\n')));
  Expect(!std::filesystem::exists(record), "then the record is removed");
  std::filesystem::remove_all(dir, error);
}

void Checks() {
  std::uint32_t vendor = 0, device = 0;
  Expect(blox7::runtime::ParseDirect3D9GpuChoice("10de:2C59", &vendor, &device) && vendor == 0x10de && device == 0x2c59,
         "a GPU choice parses");
  for (const char* bad : {"", "10de2c59", "10de:2c5", "10de:2c599", "1x0e:2c59", "10de-2c59", " 10de:2c5"}) {
    Expect(!blox7::runtime::ParseDirect3D9GpuChoice(bad, &vendor, &device), std::string("refused GPU choice '") + bad + "'");
  }
  Expect(blox7::runtime::Direct3D9MissingFeature(0x007fffff).empty(), "every feature present: nothing missing");
  Expect(blox7::runtime::Direct3D9MissingFeature(0x007fffff & ~0x2u) == "shader model 3.0", "no SM3 is named");
  Expect(blox7::runtime::Direct3D9MissingFeature(0x007fffff & ~0x204u) ==
             "vertex texture fetch from 32-bit float textures",
         "the first missing feature in the check list order is named");
  Expect(blox7::runtime::Direct3D9MissingFeature(0x007fffff & ~0x40u).empty(),
         "conditional NPOT alone is not required");
  Expect(blox7::runtime::Direct3D9MissingFeature(0x007fffff & ~0x200u) == "vertex stream offsets",
         "stream offsets are required");
  const std::uint32_t driver[4] = {32, 0, 15, 9191};
  Expect(blox7::runtime::Direct3D9DriverText(driver) == "32.0.15.9191", "driver version text");
}

}  // namespace

int main(int argc, char** argv) {
  if (argc == 3 && std::strcmp(argv[1], "--end") == 0) {
    blox7::runtime::ConfigureDirect3D9Failure(argv[2], "");
    blox7::runtime::EndDirect3D9("refused", "ended on request");
  }
  RoundTrip();
  CoreRecord();
  Lines();
  Files();
  LogLines();
  Previous();
  Checks();
  std::printf("%s\n", g_failures == 0 ? "ok" : "FAILED");
  return g_failures == 0 ? 0 : 1;
}
