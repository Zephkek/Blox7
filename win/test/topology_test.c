#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <sched.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static int g_failed;

static void fail(const char* what, const char* path) {
  printf("FAILED: %s: %s\n", what, path);
  g_failed = 1;
}

static int read_text(const char* path, char* out, size_t cap) {
  int fd = open(path, O_RDONLY | O_CLOEXEC);
  if (fd < 0) return -errno;
  ssize_t n = read(fd, out, cap - 1);
  close(fd);
  if (n < 0) return -EIO;
  out[n] = 0;
  return (int)n;
}

static int topology_file(int cpu, const char* name, char* out, size_t cap) {
  char path[128];
  snprintf(path, sizeof path, "/sys/devices/system/cpu/cpu%d/topology/%s", cpu, name);
  if (read_text(path, out, cap) <= 0) {
    fail("cannot read", path);
    return 0;
  }
  out[strcspn(out, "\n")] = 0;
  return 1;
}

static unsigned long long parse_list(const char* text) {
  unsigned long long mask = 0;
  const char* p = text;
  while (*p >= '0' && *p <= '9') {
    char* end;
    unsigned long first = strtoul(p, &end, 10), last = first;
    if (*end == '-') last = strtoul(end + 1, &end, 10);
    for (unsigned long c = first; c <= last && c < 64; c++) mask |= 1ull << c;
    p = *end == ',' ? end + 1 : end;
  }
  return mask;
}

static int list_dir(const char* path, const char* expect_name, int expect_type) {
  DIR* d = opendir(path);
  if (!d) {
    fail("cannot list", path);
    return -1;
  }
  int count = 0, found = 0;
  struct dirent* e;
  while ((e = readdir(d)) != NULL) {
    if (strcmp(e->d_name, ".") == 0 || strcmp(e->d_name, "..") == 0) continue;
    if (expect_name && strncmp(e->d_name, expect_name, strlen(expect_name)) == 0 && e->d_type == expect_type) found++;
    count++;
  }
  closedir(d);
  return expect_name ? found : count;
}

static void expect_missing(const char* path) {
  struct stat st;
  char text[64];
  if (stat(path, &st) == 0 || errno != ENOENT) fail("stat should say ENOENT", path);
  if (read_text(path, text, sizeof text) != -ENOENT) fail("open should say ENOENT", path);
}

static void expect_kind(const char* path, mode_t kind) {
  struct stat st;
  if (stat(path, &st) != 0 || (st.st_mode & S_IFMT) != kind) fail("wrong kind", path);
}

int main(int argc, char** argv) {
  setvbuf(stdout, NULL, _IONBF, 0);
  cpu_set_t allowed;
  CPU_ZERO(&allowed);
  if (sched_getaffinity(0, sizeof allowed, &allowed) != 0) {
    printf("FAILED: sched_getaffinity: %s\n", strerror(errno));
    return 1;
  }
  const int cpus = CPU_COUNT(&allowed);
  char text[256];
  read_text("/sys/devices/system/cpu/online", text, sizeof text);
  const int online = __builtin_popcountll(parse_list(text));
  const int listed = list_dir("/sys/devices/system/cpu", "cpu", DT_DIR);
  printf("online %d, affinity %d, cpu directories %d\n", online, cpus, listed);
  if (online != cpus || listed != cpus) fail("cpu counts disagree", "/sys/devices/system/cpu");

  int core[64], package[64], seen_cores = 0, seen_packages = 0;
  unsigned long long threads[64], siblings[64];
  for (int c = 0; c < cpus && c < 64; c++) {
    char core_text[32], package_text[32], threads_text[128], siblings_text[128];
    if (!topology_file(c, "core_id", core_text, sizeof core_text) ||
        !topology_file(c, "physical_package_id", package_text, sizeof package_text) ||
        !topology_file(c, "thread_siblings_list", threads_text, sizeof threads_text) ||
        !topology_file(c, "core_siblings_list", siblings_text, sizeof siblings_text)) {
      return 1;
    }
    core[c] = atoi(core_text);
    package[c] = atoi(package_text);
    threads[c] = parse_list(threads_text);
    siblings[c] = parse_list(siblings_text);
    printf("cpu%-2d core %-2d package %d threads %-8s package cpus %s\n", c, core[c], package[c], threads_text,
           siblings_text);
    if (!((threads[c] >> c) & 1)) fail("thread siblings miss the cpu itself", threads_text);
    if ((threads[c] & siblings[c]) != threads[c]) fail("thread siblings outside the package", threads_text);
    int new_core = 1, new_package = 1;
    for (int o = 0; o < c; o++) {
      if (core[o] == core[c] && package[o] == package[c]) {
        new_core = 0;
        if (threads[o] != threads[c]) fail("cpus of one core list different threads", threads_text);
      }
      if (package[o] == package[c]) {
        new_package = 0;
        if (siblings[o] != siblings[c]) fail("cpus of one package differ", siblings_text);
      }
    }
    seen_cores += new_core;
    seen_packages += new_package;
  }
  for (int c = 0; c < cpus && c < 64; c++) {
    int same = 0;
    for (int o = 0; o < cpus && o < 64; o++) same += core[o] == core[c] && package[o] == package[c];
    if (same != __builtin_popcountll(threads[c])) fail("thread siblings count is not the cpus of that core", "core_id");
  }
  printf("physical cores %d, packages %d, logical cpus %d\n", seen_cores, seen_packages, cpus);
  if (argc > 1 && atoi(argv[1]) != seen_cores) {
    printf("FAILED: expected %s physical cores\n", argv[1]);
    g_failed = 1;
  }

  if (list_dir("/sys/devices/system/cpu/cpu0", NULL, 0) != 1) fail("cpu0 should hold only topology", "cpu0");
  if (list_dir("/sys/devices/system/cpu/cpu0", "topology", DT_DIR) != 1) fail("no topology directory", "cpu0");
  if (list_dir("/sys/devices/system/cpu/cpu0/topology", NULL, 0) != 4) fail("topology should hold 4 files", "cpu0");
  if (list_dir("/sys/devices/system/cpu/cpu0/topology", "core_id", DT_REG) != 1) fail("no core_id file", "cpu0");
  expect_kind("/sys/devices/system/cpu/cpu0", S_IFDIR);
  expect_kind("/sys/devices/system/cpu/cpu0/topology", S_IFDIR);
  expect_kind("/sys/devices/system/cpu/cpu0/topology/core_id", S_IFREG);
  char path[128];
  snprintf(path, sizeof path, "/sys/devices/system/cpu/cpu%d", cpus);
  expect_missing(path);
  expect_missing("/sys/devices/system/cpu/cpu00");
  expect_missing("/sys/devices/system/cpu/cpu0x");
  expect_missing("/sys/devices/system/cpu/cpu0/topology/nope");
  expect_missing("/sys/devices/system/cpu/cpu0/topology/core_id/x");
  expect_missing("/sys/devices/system/cpu/cpu0/cpufreq/cpuinfo_max_freq");
  expect_missing("/sys/devices/system/cpu/cpu0/tsc_freq_khz");
  if (open("/sys/devices/system/cpu/cpu0/topology/core_id", O_WRONLY) >= 0 || errno != EACCES) {
    fail("writing should say EACCES", "core_id");
  }
  printf(g_failed ? "FAILED\n" : "ok\n");
  return g_failed;
}
