#include "runtime/process_diagnostics.h"

#include <signal.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>

#include <cerrno>
#include <cstddef>
#include <cstdint>

namespace blox7::runtime {
namespace {

volatile sig_atomic_t current_stage = 0;

const char* StageName() {
  switch (current_stage) {
    case 1: return "native-runtime";
    case 2: return "shutdown";
    default: return "startup";
  }
}

void WriteBytes(const char* bytes, std::size_t size) {
  while (size > 0) {
    const ssize_t count = write(STDERR_FILENO, bytes, size);
    if (count < 0 && errno == EINTR) continue;
    if (count <= 0) return;
    bytes += count;
    size -= static_cast<std::size_t>(count);
  }
}

void Text(const char* text) {
  std::size_t length = 0;
  while (text[length] != '\0') ++length;
  WriteBytes(text, length);
}

void Number(std::uint64_t value, unsigned base = 10) {
  char buffer[32];
  std::size_t start = sizeof(buffer);
  do {
    buffer[--start] = "0123456789abcdef"[value % base];
    value /= base;
  } while (value != 0);
  WriteBytes(buffer + start, sizeof(buffer) - start);
}

void SignedNumber(long value) {
  if (value < 0) {
    Text("-");
    Number(static_cast<std::uint64_t>(-(value + 1)) + 1);
  } else {
    Number(static_cast<std::uint64_t>(value));
  }
}

void CpuTime(const char* label, clockid_t clock) {
  Text(label);
  timespec time{};
  if (clock_gettime(clock, &time) == 0) {
    Number(static_cast<std::uint64_t>(time.tv_sec) * 1000000000ULL +
           static_cast<std::uint64_t>(time.tv_nsec));
  } else {
    Text("unavailable");
  }
}

void Snapshot() {
  Text("[diagnostic] stage=");
  Text(StageName());
  Text(" pid=");
  Number(getpid());
  Text(" ppid=");
  Number(getppid());
  Text(" tid=");
  SignedNumber(syscall(SYS_gettid));
  CpuTime(" process_cpu_ns=", CLOCK_PROCESS_CPUTIME_ID);
  CpuTime(" thread_cpu_ns=", CLOCK_THREAD_CPUTIME_ID);
  CpuTime(" monotonic_ns=", CLOCK_MONOTONIC);
  Text("\n");
}

}  // namespace

void LogProcessDiagnostics(ProcessDiagnosticStage stage) {
  current_stage = static_cast<sig_atomic_t>(stage);
  Snapshot();
}

}  // namespace blox7::runtime
