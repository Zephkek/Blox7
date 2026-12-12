#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <sys/file.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <system_error>

extern "C" int renameat2(int, const char*, int, const char*, unsigned);

namespace {

namespace fs = std::filesystem;

const fs::path kRoot = "/tmp/fsrules";
int g_failed;

void check(bool ok, const std::string& what) {
  const int error = errno;
  std::printf("%s %s%s%s\n", ok ? "ok  " : "FAIL", what.c_str(), ok ? "" : ", errno ", ok ? "" : std::strerror(error));
  if (!ok) g_failed = 1;
}

std::string at(const char* name) { return (kRoot / name).string(); }

void put(const std::string& path, const std::string& text) {
  std::ofstream(path, std::ios::binary | std::ios::trunc) << text;
}

std::string get(const std::string& path) {
  std::ifstream file(path, std::ios::binary);
  return std::string(std::istreambuf_iterator<char>(file), {});
}

bool there(const std::string& path) { return access(path.c_str(), F_OK) == 0; }

std::string listed_name(const char* name) {
  DIR* dir = opendir(kRoot.c_str());
  std::string found;
  for (dirent* entry; dir != nullptr && (entry = readdir(dir)) != nullptr;) {
    if (strcasecmp(entry->d_name, name) == 0) found = entry->d_name;
  }
  if (dir != nullptr) closedir(dir);
  return found;
}

void links_are_not_entered() {
  fs::create_directories(kRoot / "payload/assets");
  put(at("payload/assets/font.ttf"), "keep me");
  fs::create_directories(kRoot / "bin");
  std::error_code error;
  fs::create_directory_symlink(kRoot / "payload/assets", kRoot / "bin/assets", error);
  check(!error, "a folder link is made");
  int fd = open(at("bin/assets").c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
  check(fd < 0 && (errno == ENOTDIR || errno == ELOOP), "O_DIRECTORY | O_NOFOLLOW does not open a folder link");
  if (fd >= 0) close(fd);
  fd = open(at("bin/assets").c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
  check(fd < 0 && errno == ELOOP, "O_NOFOLLOW on it is ELOOP");
  if (fd >= 0) close(fd);
  fd = open(at("bin/assets").c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
  check(fd >= 0, "without O_NOFOLLOW the link opens the folder");
  if (fd >= 0) close(fd);
  fd = open(at("payload/assets").c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
  check(fd >= 0, "O_NOFOLLOW opens a real folder");
  if (fd >= 0) close(fd);
  fs::remove_all(kRoot / "bin", error);
  check(!error && !there(at("bin")), "remove_all removes a folder that holds a link");
  check(get(at("payload/assets/font.ttf")) == "keep me", "and leaves the files behind the link alone");
}

void renames() {
  mkdir(at("same").c_str(), 0700);
  check(rename(at("same").c_str(), at("same").c_str()) == 0 && there(at("same")),
        "renaming an empty folder to its own name keeps it");
  mkdir(at("Cased").c_str(), 0700);
  put(at("Cased/file"), "inside");
  check(rename(at("Cased").c_str(), at("cased").c_str()) == 0 && listed_name("cased") == "cased" &&
            get(at("cased/file")) == "inside",
        "a folder's letter case can change");
  mkdir(at("Empty").c_str(), 0700);
  check(rename(at("Empty").c_str(), at("empty").c_str()) == 0 && listed_name("empty") == "empty",
        "an empty folder's too");
  put(at("Name"), "text");
  check(rename(at("Name").c_str(), at("name").c_str()) == 0 && listed_name("name") == "name" && get(at("name")) == "text",
        "and a file's");
  mkdir(at("over").c_str(), 0700);
  check(rename(at("same").c_str(), at("over").c_str()) == 0 && !there(at("same")) && there(at("over")),
        "a folder replaces an empty folder");
  mkdir(at("again").c_str(), 0700);
  check(rename(at("again").c_str(), at("cased").c_str()) != 0 && errno == ENOTEMPTY && there(at("cased/file")),
        "but not a full one (ENOTEMPTY)");
  check(rename(at("name").c_str(), at("again").c_str()) != 0 && errno == EISDIR, "a file does not replace a folder (EISDIR)");
  check(rename(at("again").c_str(), at("name").c_str()) != 0 && errno == ENOTDIR && get(at("name")) == "text",
        "a folder does not replace a file (ENOTDIR)");
  put(at("a"), "AAA");
  put(at("b"), "BBB");
  check(renameat2(AT_FDCWD, at("a").c_str(), AT_FDCWD, at("b").c_str(), 1 << 1) != 0 && errno == EINVAL &&
            get(at("a")) == "AAA" && get(at("b")) == "BBB",
        "RENAME_EXCHANGE is refused with EINVAL, both files keep their data");
  check(renameat2(AT_FDCWD, at("a").c_str(), AT_FDCWD, at("b").c_str(), 1 << 0) != 0 && errno == EEXIST,
        "RENAME_NOREPLACE does not replace (EEXIST)");
  check(renameat2(AT_FDCWD, at("a").c_str(), AT_FDCWD, at("A").c_str(), 1 << 0) == 0 && listed_name("a") == "A",
        "RENAME_NOREPLACE can change the letter case");
}

void trailing_slashes() {
  put(at("plain"), "x");
  const std::string slashed = at("plain") + "/";
  int fd = open(slashed.c_str(), O_RDONLY | O_CLOEXEC);
  check(fd < 0 && errno == ENOTDIR, "\"file/\" does not open (ENOTDIR)");
  if (fd >= 0) close(fd);
  struct stat st {};
  check(stat(slashed.c_str(), &st) != 0 && errno == ENOTDIR, "nor does it stat");
  fd = open((at("made") + "/").c_str(), O_WRONLY | O_CREAT | O_CLOEXEC, 0600);
  check(fd < 0 && errno == EISDIR && !there(at("made")), "O_CREAT with \"new/\" makes nothing (EISDIR)");
  if (fd >= 0) close(fd);
  check(stat((at("over") + "/").c_str(), &st) == 0 && S_ISDIR(st.st_mode), "\"folder/\" is the folder");
}

void times_through_a_reader() {
  put(at("stamped"), "x");
  const timespec times[2] = {{1000000000, 0}, {1100000000, 0}};
  int fd = open(at("stamped").c_str(), O_RDONLY | O_CLOEXEC);
  check(futimens(fd, times) == 0, "futimens works through a read-only descriptor");
  struct stat st {};
  check(fstat(fd, &st) == 0 && st.st_mtim.tv_sec == 1100000000 && st.st_atim.tv_sec == 1000000000, "and sets both times");
  close(fd);
  fd = open(at("over").c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
  check(futimens(fd, times) == 0 && stat(at("over").c_str(), &st) == 0 && st.st_mtim.tv_sec == 1100000000,
        "a folder's times can be set the same way");
  close(fd);
}

void locks() {
  put(at("lock"), "lockdata");
  const int a = open(at("lock").c_str(), O_RDWR | O_CLOEXEC), b = open(at("lock").c_str(), O_RDWR | O_CLOEXEC);
  char c = 0;
  check(flock(a, LOCK_SH) == 0 && pwrite(a, "L", 1, 0) == 1, "a shared lock does not stop writes");
  check(flock(b, LOCK_SH | LOCK_NB) == 0, "two descriptors share it");
  check(flock(a, LOCK_EX | LOCK_NB) != 0 && errno == EWOULDBLOCK, "an upgrade waits for the other reader");
  check(flock(b, LOCK_UN) == 0 && flock(a, LOCK_EX | LOCK_NB) == 0, "and works once it is alone");
  check(flock(a, LOCK_EX | LOCK_NB) == 0, "locking again is fine");
  check(flock(b, LOCK_EX | LOCK_NB) != 0 && errno == EWOULDBLOCK, "the other descriptor is kept out");
  check(pread(b, &c, 1, 0) == 1 && c == 'L' && pwrite(b, "M", 1, 0) == 1, "but still reads and writes, the lock is advisory");
  const int d = dup(a);
  check(flock(d, LOCK_UN) == 0 && flock(b, LOCK_EX | LOCK_NB) == 0, "a duplicate descriptor unlocks for all");
  close(d);
  close(b);
  check(flock(a, LOCK_EX | LOCK_NB) == 0, "closing the descriptor drops its lock");
  check(flock(a, 0) != 0 && errno == EINVAL, "an unknown operation is EINVAL");
  close(a);
}

void descriptor_flags() {
  const int fd = open(at("lock").c_str(), O_RDONLY);
  check(ioctl(fd, FIOCLEX) == 0 && fcntl(fd, F_GETFD) == FD_CLOEXEC, "FIOCLEX sets close-on-exec");
  check(ioctl(fd, FIONCLEX) == 0 && fcntl(fd, F_GETFD) == 0, "FIONCLEX clears it");
  close(fd);
}

}  // namespace

int main() {
  std::error_code ignored;
  fs::remove_all(kRoot, ignored);
  fs::create_directories(kRoot);
  links_are_not_entered();
  renames();
  trailing_slashes();
  times_through_a_reader();
  locks();
  descriptor_flags();
  fs::remove_all(kRoot, ignored);
  check(!there(kRoot.string()), "the test folder is gone at the end");
  std::printf(g_failed ? "FAILED\n" : "ok\n");
  return g_failed;
}
