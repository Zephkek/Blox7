#include <fcntl.h>
#include <sys/mman.h>
#include <sys/sysinfo.h>
#include <time.h>
#include <unistd.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>

#include "../libc/w32_available.h"

extern "C" void* __w32_pe_open(const char* utf8_path);
extern "C" void* __w32_pe_symbol(void* module, const char* name);

namespace {

constexpr std::uint64_t kMebibyte = 1024U * 1024U;
constexpr std::int64_t kSecond = 1000000000;

int g_failed;

void Expect(bool ok, const char* what) {
  if (!ok) {
    std::printf("FAILED: %s\n", what);
    g_failed = 1;
  }
}

struct Sample {
  std::int64_t at;
  std::uint64_t windows;
};

std::uint64_t Reference(const std::vector<Sample>& samples, std::size_t index) {
  const std::int64_t period = samples[index].at / kW32AvailableHoldNs;
  std::uint64_t told = samples[index].windows;
  for (std::size_t i = index; i-- > 0 && samples[i].at / kW32AvailableHoldNs >= period - 1;) {
    told = std::min(told, samples[i].windows);
  }
  return told;
}

std::uint32_t Random(std::uint32_t* state) {
  *state = *state * 1664525U + 1013904223U;
  return *state >> 8;
}

void TestReference() {
  std::uint32_t seed = 35;
  std::vector<Sample> samples;
  std::int64_t at = 7 * kSecond + 123456789;
  std::int64_t mb = 600;
  for (int i = 0; i < 20000; ++i) {
    at += 1000000 + static_cast<std::int64_t>(Random(&seed) % 700) * 1000000;
    if (Random(&seed) % 97 == 0) at += 3 * kSecond;
    mb = std::clamp<std::int64_t>(mb + static_cast<std::int64_t>(Random(&seed) % 81) - 40, 20, 4000);
    const std::uint32_t pick = Random(&seed) % 100;
    const std::int64_t excursion = pick < 5 ? 300 : pick < 10 ? -300 : 0;
    samples.push_back({at, static_cast<std::uint64_t>(std::max<std::int64_t>(mb + excursion, 1)) * kMebibyte});
  }
  W32Available state;
  std::size_t mismatches = 0, above = 0, away = 0, held = 0;
  std::uint64_t last = samples[0].windows;
  for (std::size_t i = 0; i < samples.size(); ++i) {
    const std::uint64_t windows = samples[i].windows;
    const std::uint64_t told = w32_available_next(&state, windows, samples[i].at);
    mismatches += told != Reference(samples, i);
    above += told > windows;
    away += told < std::min(last, windows) || told > std::max(last, windows);
    held += told < windows;
    last = told;
  }
  std::printf("reference: %zu samples, %zu held under windows, %zu differ\n", samples.size(), held, mismatches);
  Expect(mismatches == 0, "the told value is the lowest windows value of this and the last 2 s period");
  Expect(above == 0, "roblox is never told more than windows has free");
  Expect(away == 0, "the told value only moves toward windows, so it never crosses a line more often than windows");
  Expect(held > samples.size() / 10, "rises are held");
}

void TestTiming() {
  W32Available a;
  const std::int64_t t0 = 40 * kSecond;
  Expect(w32_available_next(&a, 900 * kMebibyte, t0) == 900 * kMebibyte, "the first value is told as is");
  Expect(w32_available_next(&a, 500 * kMebibyte, t0 + kSecond / 2) == 500 * kMebibyte, "a drop is told at once");
  Expect(w32_available_next(&a, 950 * kMebibyte, t0 + kSecond) == 500 * kMebibyte, "a rise is held");
  Expect(w32_available_next(&a, 950 * kMebibyte, t0 + 3 * kSecond) == 500 * kMebibyte,
         "a rise is held through the next period");
  Expect(w32_available_next(&a, 950 * kMebibyte, t0 + 4 * kSecond) == 950 * kMebibyte,
         "a rise that lasted a whole period is told");
  Expect(w32_available_next(&a, 60 * kMebibyte, t0 + 4 * kSecond + 1) == 60 * kMebibyte,
         "an emergency is told at once");
  Expect(w32_available_next(&a, 700 * kMebibyte, t0 + 9 * kSecond) == 700 * kMebibyte,
         "after more than a period without a reading the new value is told as is");

  W32Available b;
  std::uint64_t highest = 0;
  for (std::int64_t at = 100 * kSecond + kSecond / 2; at < 160 * kSecond; at += kSecond / 23) {
    const bool blip = at % (5 * kSecond / 2) < 3 * kSecond / 10;
    highest = std::max(highest, w32_available_next(&b, (blip ? 280 : 200) * kMebibyte, at));
  }
  Expect(highest == 200 * kMebibyte, "0.3 s rises every 2.5 s over 200 MB never reach roblox");
}

using GlobalMemoryStatusExFn = int(__attribute__((ms_abi)) *)(void*);

struct MemoryStatus {
  std::uint32_t length;
  std::uint32_t load;
  std::uint64_t total_phys, avail_phys, total_page, avail_page, total_virtual, avail_virtual, avail_extended;
};

long long WindowsAvailableKb() {
  static const auto status = reinterpret_cast<GlobalMemoryStatusExFn>(
      __w32_pe_symbol(__w32_pe_open("kernel32.dll"), "GlobalMemoryStatusEx"));
  MemoryStatus m{};
  m.length = sizeof m;
  return status != nullptr && status(&m) ? static_cast<long long>(m.avail_phys / 1024) : -1;
}

long long MeminfoKb(int fd, const char* key) {
  char buf[4096];
  const ssize_t n = pread(fd, buf, sizeof buf - 1, 0);
  if (n <= 0) return -1;
  buf[n] = 0;
  const char* line = std::strstr(buf, key);
  long long kb = -1;
  return line && std::sscanf(line + std::strlen(key), " %lld kB", &kb) == 1 ? kb : -1;
}

void TestLive() {
  constexpr long long kMarginKb = 64 * 1024;
  const long long touch_kb = std::min<long long>(1024 * 1024, WindowsAvailableKb() / 3);
  Expect(touch_kb >= 128 * 1024, "windows has 384 MB free for the live check");
  if (touch_kb < 128 * 1024) return;
  const int fd = open("/proc/meminfo", O_RDONLY);
  Expect(fd >= 0, "/proc/meminfo opens");
  if (fd < 0) return;
  usleep(20000);
  const long long a0 = MeminfoKb(fd, "MemAvailable:");
  usleep(20000);
  Expect(MeminfoKb(fd, "MemFree:") == MeminfoKb(fd, "MemAvailable:"), "MemFree is what MemAvailable says");
  char* block = static_cast<char*>(mmap(nullptr, static_cast<size_t>(touch_kb) * 1024, PROT_READ | PROT_WRITE,
                                        MAP_PRIVATE | MAP_ANONYMOUS, -1, 0));
  Expect(block != MAP_FAILED, "the block maps");
  if (block == MAP_FAILED) return;
  std::memset(block, 0x5a, static_cast<size_t>(touch_kb) * 1024);
  usleep(20000);
  const long long a1 = MeminfoKb(fd, "MemAvailable:");
  const long long w1 = WindowsAvailableKb();
  munmap(block, static_cast<size_t>(touch_kb) * 1024);
  usleep(20000);
  const long long a2 = MeminfoKb(fd, "MemAvailable:");
  const long long w2 = WindowsAvailableKb();
  struct sysinfo si {};
  Expect(sysinfo(&si) == 0, "sysinfo works");
  const long long s2 = static_cast<long long>(si.freeram / 1024);
  usleep(4500000);
  const long long a3 = MeminfoKb(fd, "MemAvailable:");
  const long long w3 = WindowsAvailableKb();
  close(fd);
  std::printf("live: MemAvailable %lld MB, %lld MB after touching %lld MB (windows %lld), %lld MB after giving it "
              "back (windows %lld, sysinfo %lld), %lld MB 4.5 s later (windows %lld)\n",
              a0 / 1024, a1 / 1024, touch_kb / 1024, w1 / 1024, a2 / 1024, w2 / 1024, s2 / 1024, a3 / 1024, w3 / 1024);
  Expect(a0 > 0 && a1 > 0 && a0 - a1 >= touch_kb / 2, "the drop is told at once");
  Expect(a1 <= w1 + kMarginKb, "roblox is not told more than windows has free");
  Expect(w2 - a2 >= touch_kb / 2, "the memory coming back is not told at once");
  Expect(s2 <= a2 + kMarginKb, "sysinfo holds the rise too");
  Expect(a3 >= w3 - kMarginKb && a3 <= w3 + kMarginKb, "the rise is told once it lasted the hold");
}

}  // namespace

int main() {
  TestReference();
  TestTiming();
  TestLive();
  std::printf(g_failed ? "FAILED\n" : "ok\n");
  return g_failed;
}
