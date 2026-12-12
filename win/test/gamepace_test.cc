#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <openssl/ec_key.h>
#include <openssl/evp.h>
#include <openssl/nid.h>
#include <openssl/pem.h>
#include <openssl/ssl.h>
#include <openssl/x509.h>
#include <openssl/x509v3.h>
#include <spawn.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include <zlib.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <thread>
#include <vector>

#include "update/apk_bundle.h"
#include "update/http_download.h"
#include "update/payload_integrity.h"
#include "update/zip_archive.h"

extern "C" void* __w32_pe_open(const char* utf8_path);
extern "C" void* __w32_pe_symbol(void* module, const char* name);
extern char** environ;

namespace {

namespace fs = std::filesystem;

constexpr std::size_t kKiB = 1024;
constexpr std::size_t kMiB = 1024 * 1024;

int g_failed;

void check(bool ok, const std::string& what) {
  std::printf("%s %s\n", ok ? "ok  " : "FAIL", what.c_str());
  if (!ok) g_failed = 1;
}

double now_seconds(clockid_t clock) {
  timespec now{};
  clock_gettime(clock, &now);
  return static_cast<double>(now.tv_sec) + static_cast<double>(now.tv_nsec) / 1e9;
}

struct Run {
  double wall = 0;
  double cpu = 0;
};

template <typename Work>
Run timed(Work work) {
  const double wall = now_seconds(CLOCK_MONOTONIC);
  const double cpu = now_seconds(CLOCK_PROCESS_CPUTIME_ID);
  work();
  return {now_seconds(CLOCK_MONOTONIC) - wall, now_seconds(CLOCK_PROCESS_CPUTIME_ID) - cpu};
}

template <typename Measure>
Run fastest(Measure measure) {
  Run best = measure();
  for (int round = 0; round < 2; ++round) {
    const Run next = measure();
    if (next.wall < best.wall) best = next;
  }
  return best;
}

class Game {
 public:
  Game() {
    using CreateEventWFn = void*(__attribute__((ms_abi)) *)(void*, int, int, const char16_t*);
    void* kernel32 = __w32_pe_open("kernel32.dll");
    const auto create = reinterpret_cast<CreateEventWFn>(__w32_pe_symbol(kernel32, "CreateEventW"));
    set_ = reinterpret_cast<EventFn>(__w32_pe_symbol(kernel32, "SetEvent"));
    reset_ = reinterpret_cast<EventFn>(__w32_pe_symbol(kernel32, "ResetEvent"));
    const std::string name = "Local\\Blox7GamePaceTest-" + std::to_string(getpid());
    const std::u16string wide(name.begin(), name.end());
    event_ = create(nullptr, 1, 0, wide.c_str());
    setenv("BLOX7_GAME_EVENT", name.c_str(), 1);
    setenv("BLOX7_RUNTIME_PID", std::to_string(getpid()).c_str(), 1);
  }
  bool ready() const { return event_ != nullptr; }
  void start() { set_(event_); }
  void stop() { reset_(event_); }

 private:
  using EventFn = int(__attribute__((ms_abi)) *)(void*);
  void* event_ = nullptr;
  EventFn set_ = nullptr;
  EventFn reset_ = nullptr;
};

class Origin {
 public:
  bool Start(const char* ca_file) {
    EC_KEY* ec = EC_KEY_new_by_curve_name(NID_X9_62_prime256v1);
    EVP_PKEY* key = EVP_PKEY_new();
    X509* cert = X509_new();
    if (ec == nullptr || key == nullptr || cert == nullptr || !EC_KEY_generate_key(ec) ||
        !EVP_PKEY_assign_EC_KEY(key, ec)) {
      return false;
    }
    X509_set_version(cert, 2);
    ASN1_INTEGER_set(X509_get_serialNumber(cert), 1);
    X509_gmtime_adj(X509_getm_notBefore(cert), -3600);
    X509_gmtime_adj(X509_getm_notAfter(cert), 3600);
    X509_set_pubkey(cert, key);
    X509_NAME* name = X509_get_subject_name(cert);
    X509_NAME_add_entry_by_txt(name, "CN", MBSTRING_ASC, reinterpret_cast<const unsigned char*>("127.0.0.1"), -1, -1,
                               0);
    X509_set_issuer_name(cert, name);
    GENERAL_NAMES* names = GENERAL_NAMES_new();
    GENERAL_NAME* ip = GENERAL_NAME_new();
    ASN1_OCTET_STRING* address = ASN1_OCTET_STRING_new();
    const unsigned char loopback[4] = {127, 0, 0, 1};
    ASN1_OCTET_STRING_set(address, loopback, 4);
    GENERAL_NAME_set0_value(ip, GEN_IPADD, address);
    sk_GENERAL_NAME_push(names, ip);
    X509_add1_ext_i2d(cert, NID_subject_alt_name, names, 0, 0);
    GENERAL_NAMES_free(names);
    if (!X509_sign(cert, key, EVP_sha256())) return false;
    FILE* pem = std::fopen(ca_file, "w");
    if (pem == nullptr || !PEM_write_X509(pem, cert)) return false;
    std::fclose(pem);
    ctx_ = SSL_CTX_new(TLS_server_method());
    if (ctx_ == nullptr || !SSL_CTX_use_certificate(ctx_, cert) || !SSL_CTX_use_PrivateKey(ctx_, key)) return false;
    X509_free(cert);
    EVP_PKEY_free(key);

    listener_ = socket(AF_INET, SOCK_STREAM, 0);
    sockaddr_in address_in{};
    address_in.sin_family = AF_INET;
    address_in.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    socklen_t length = sizeof address_in;
    if (listener_ < 0 || bind(listener_, reinterpret_cast<sockaddr*>(&address_in), sizeof address_in) != 0 ||
        listen(listener_, 16) != 0 || getsockname(listener_, reinterpret_cast<sockaddr*>(&address_in), &length) != 0) {
      return false;
    }
    port_ = ntohs(address_in.sin_port);
    thread_ = std::thread([this] { Run(); });
    return true;
  }

  void Stop() {
    shutdown(listener_, SHUT_RDWR);
    close(listener_);
    thread_.join();
    for (std::thread& connection : connections_) connection.join();
  }

  std::string proxy() const { return "http://127.0.0.1:" + std::to_string(port_); }

 private:
  static std::string ReadHead(int connection, SSL* ssl) {
    std::string head;
    char byte = 0;
    while (head.size() < 8192 && head.find("\r\n\r\n") == std::string::npos) {
      const int got = ssl != nullptr ? SSL_read(ssl, &byte, 1) : static_cast<int>(read(connection, &byte, 1));
      if (got <= 0) return {};
      head.push_back(byte);
    }
    return head;
  }

  void Run() {
    while (true) {
      const int connection = accept(listener_, nullptr, nullptr);
      if (connection < 0) return;
      connections_.emplace_back([this, connection] { Serve(connection); });
    }
  }

  void Serve(int connection) {
    static const char kConnected[] = "HTTP/1.1 200 Connection established\r\n\r\n";
    if (ReadHead(connection, nullptr).rfind("CONNECT ", 0) != 0 ||
        write(connection, kConnected, sizeof kConnected - 1) != static_cast<ssize_t>(sizeof kConnected - 1)) {
      close(connection);
      return;
    }
    SSL* ssl = SSL_new(ctx_);
    SSL_set_fd(ssl, connection);
    const std::string request = SSL_accept(ssl) == 1 ? ReadHead(connection, ssl) : std::string();
    const std::size_t path = request.find(" /bytes/");
    if (path != std::string::npos) {
      const std::size_t bytes = std::strtoull(request.c_str() + path + 8, nullptr, 10);
      const std::string head = "HTTP/1.1 200 OK\r\nContent-Length: " + std::to_string(bytes) +
                               "\r\nETag: \"blox7-pace\"\r\nConnection: close\r\n\r\n";
      const std::string chunk(16 * kKiB, 'p');
      bool ok = SSL_write(ssl, head.data(), static_cast<int>(head.size())) > 0;
      for (std::size_t sent = 0; ok && sent < bytes; sent += chunk.size()) {
        const std::size_t size = std::min(chunk.size(), bytes - sent);
        ok = SSL_write(ssl, chunk.data(), static_cast<int>(size)) == static_cast<int>(size);
      }
    }
    SSL_shutdown(ssl);
    SSL_free(ssl);
    close(connection);
  }

  SSL_CTX* ctx_ = nullptr;
  int listener_ = -1;
  int port_ = 0;
  std::thread thread_;
  std::vector<std::thread> connections_;
};

bool download(const fs::path& root, std::size_t bytes) {
  static int serial = 0;
  blox7::update::HttpTransferRequest request;
  request.url = "https://127.0.0.1/bytes/" + std::to_string(bytes);
  request.allowed_hosts = {"127.0.0.1"};
  request.maximum_bytes = 64 * kMiB;
  request.transfer_timeout_ms = 0;
  const fs::path destination = root / ("download-" + std::to_string(++serial));
  const blox7::update::HttpDownloadResult result = blox7::update::DownloadFile(request, destination);
  if (!result) std::printf("     download failed: %s\n", result.error.c_str());
  std::error_code error;
  return result && fs::file_size(destination, error) == bytes;
}

void write_file(const fs::path& path, std::size_t bytes, char fill) {
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  const std::string block(kMiB, fill);
  for (std::size_t done = 0; done < bytes; done += block.size())
    out.write(block.data(), static_cast<std::streamsize>(block.size()));
}

void put16(std::string* out, std::uint16_t value) {
  out->push_back(static_cast<char>(value & 0xff));
  out->push_back(static_cast<char>(value >> 8));
}

void put32(std::string* out, std::uint32_t value) {
  put16(out, static_cast<std::uint16_t>(value & 0xffff));
  put16(out, static_cast<std::uint16_t>(value >> 16));
}

void write_stored_zip(const fs::path& path, const std::string& name, std::size_t bytes) {
  const std::string data(bytes, 'z');
  const std::uint32_t crc =
      static_cast<std::uint32_t>(crc32(crc32(0L, nullptr, 0), reinterpret_cast<const Bytef*>(data.data()),
                                       static_cast<uInt>(data.size())));
  const auto header = [&](std::string* out, bool central) {
    put32(out, central ? 0x02014b50U : 0x04034b50U);
    if (central) put16(out, 20);
    put16(out, 20);
    put16(out, 0);
    put16(out, 0);
    put16(out, 0);
    put16(out, 0x21);
    put32(out, crc);
    put32(out, static_cast<std::uint32_t>(bytes));
    put32(out, static_cast<std::uint32_t>(bytes));
    put16(out, static_cast<std::uint16_t>(name.size()));
    put16(out, 0);
    if (central) {
      put16(out, 0);
      put16(out, 0);
      put16(out, 0);
      put32(out, 0);
      put32(out, 0);
    }
    out->append(name);
  };
  std::string local;
  header(&local, false);
  std::string central;
  header(&central, true);
  std::string end;
  put32(&end, 0x06054b50U);
  put16(&end, 0);
  put16(&end, 0);
  put16(&end, 1);
  put16(&end, 1);
  put32(&end, static_cast<std::uint32_t>(central.size()));
  put32(&end, static_cast<std::uint32_t>(local.size() + data.size()));
  put16(&end, 0);
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  out << local << data << central << end;
}

std::string self() {
  char path[4096] = {};
  const ssize_t size = readlink("/proc/self/exe", path, sizeof path - 1);
  return size > 0 ? std::string(path, static_cast<std::size_t>(size)) : std::string();
}

std::string updater_output(const fs::path& root, const std::string& event) {
  setenv("BLOX7_GAME_EVENT", event.c_str(), 1);
  const fs::path input = root / "updater-input.bin";
  write_file(input, 4 * kMiB, 'u');
  const fs::path output = root / "updater-output.txt";
  const int descriptor = open(output.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
  posix_spawn_file_actions_t actions;
  posix_spawn_file_actions_init(&actions);
  posix_spawn_file_actions_adddup2(&actions, descriptor, STDOUT_FILENO);
  posix_spawn_file_actions_adddup2(&actions, descriptor, STDERR_FILENO);
  std::string me = self();
  std::string file = input.string();
  char role[] = "hash";
  char* arguments[] = {me.data(), role, file.data(), nullptr};
  pid_t pid = -1;
  if (descriptor >= 0 && posix_spawn(&pid, me.c_str(), &actions, nullptr, arguments, environ) == 0)
    waitpid(pid, nullptr, 0);
  posix_spawn_file_actions_destroy(&actions);
  if (descriptor >= 0) close(descriptor);
  std::ifstream in(output, std::ios::binary);
  return std::string(std::istreambuf_iterator<char>(in), {});
}

void report(const char* what, const Run& free, const Run& game) {
  std::printf("     %s: no game %.3f s (cpu %.3f s), game %.3f s (cpu %.3f s)\n", what, free.wall, free.cpu, game.wall,
              game.cpu);
}

void check_paced(const char* what, const Run& free, const Run& game, const Run& after) {
  report(what, free, game);
  std::printf("     %s again without a game: %.3f s\n", what, after.wall);
  check(game.wall >= 2.0 * free.wall, std::string(what) + " takes at least twice as long while a game runs");
  check(game.cpu <= 0.45 * game.wall, std::string(what) + " keeps the cpu at or below 45% while a game runs");
  check(after.wall <= 2.0 * free.wall + 0.05, std::string(what) + " is back at full speed once the game ends");
}

}  // namespace

int main(int argc, char** argv) {
  if (argc == 3 && std::strcmp(argv[1], "hash") == 0) {
    std::printf("%s\n", blox7::update::HashRegularFile(argv[2]).empty() ? "failed" : "hashed");
    return 0;
  }
  const fs::path root = "/tmp/gamepace";
  fs::remove_all(root);
  fs::create_directories(root);
  Game game;
  if (!game.ready()) {
    std::printf("FAIL the game event could not be created\nFAILED\n");
    return 1;
  }

  const std::string ca_file = (root / "origin.pem").string();
  Origin origin;
  if (!origin.Start(ca_file.c_str())) {
    std::printf("FAIL the local origin did not start\nFAILED\n");
    return 1;
  }
  setenv("BLOX7_CA_BUNDLE", ca_file.c_str(), 1);
  for (const char* name : {"no_proxy", "NO_PROXY", "all_proxy", "ALL_PROXY", "HTTPS_PROXY"}) unsetenv(name);
  setenv("https_proxy", origin.proxy().c_str(), 1);

  bool done = false;
  const Run free = timed([&] { done = download(root, 4 * kMiB); });
  check(done, "a 4 MiB download without a game completes");
  std::printf("     no game: 4 MiB in %.3f s\n", free.wall);
  check(free.wall < 1.5, "without a game the download is not capped");

  game.start();
  const Run capped = timed([&] { done = download(root, 512 * kKiB); });
  const double rate = 512.0 / capped.wall;
  std::printf("     game: 512 KiB in %.3f s, %.0f KiB/s\n", capped.wall, rate);
  check(done, "a 512 KiB download during a game completes");
  check(rate <= 150, "during a game the download stays at or below 150 KiB/s");
  check(rate >= 64, "during a game the download still moves at half the cap or more");

  Run ending;
  std::thread later([&] {
    ending = timed([&] { done = download(root, 4 * kMiB); });
  });
  usleep(1500 * 1000);
  game.stop();
  later.join();
  std::printf("     game ends 1.5 s into a 4 MiB download: done in %.3f s\n", ending.wall);
  check(done && ending.wall < 4.0, "a download goes back to full speed as soon as the game ends");
  origin.Stop();

  const fs::path big = root / "big.bin";
  write_file(big, 128 * kMiB, 'h');
  const auto hash = [&] { return timed([&] { blox7::update::HashRegularFile(big); }); };
  const Run hash_free = fastest(hash);
  game.start();
  const Run hash_game = hash();
  game.stop();
  check_paced("hashing 128 MiB", hash_free, hash_game, fastest(hash));

  const fs::path tree = root / "assets";
  fs::create_directories(tree);
  for (int index = 0; index < 32; ++index) write_file(tree / ("file-" + std::to_string(index)), 2 * kMiB, 'a');
  const auto hash_tree = [&] { return timed([&] { blox7::update::HashAssetTree(tree, nullptr); }); };
  const Run tree_free = fastest(hash_tree);
  game.start();
  const Run tree_game = hash_tree();
  game.stop();
  check_paced("hashing 32 asset files", tree_free, tree_game, fastest(hash_tree));

  const fs::path linked = root / "linked";
  fs::create_directories(linked);
  write_file(linked / "file-0", 32 * kMiB, 'l');
  std::error_code link_error;
  for (int index = 1; index < 32 && !link_error; ++index)
    fs::create_hard_link(linked / "file-0", linked / ("file-" + std::to_string(index)), link_error);
  check(!link_error, "32 links to one 32 MiB file make a 1 GiB asset tree");
  const Run linked_free = fastest([&] { return timed([&] { blox7::update::HashAssetTree(linked, nullptr); }); });
  double start_wall = 0;
  double start_cpu = 0;
  std::thread starter([&] {
    usleep(static_cast<useconds_t>(std::max(5000.0, linked_free.wall * 250000.0)));
    start_wall = now_seconds(CLOCK_MONOTONIC);
    start_cpu = now_seconds(CLOCK_PROCESS_CPUTIME_ID);
    game.start();
  });
  blox7::update::HashAssetTree(linked, nullptr);
  const Run rest{now_seconds(CLOCK_MONOTONIC) - start_wall, now_seconds(CLOCK_PROCESS_CPUTIME_ID) - start_cpu};
  starter.join();
  game.stop();
  std::printf("     a game starts a quarter into hashing 1 GiB (%.3f s without a game): the rest takes %.3f s, cpu %.3f s\n",
              linked_free.wall, rest.wall, rest.cpu);
  check(start_wall > 0 && rest.wall > 0, "the game starts while the asset tree is being hashed");
  check(rest.cpu <= 0.45 * rest.wall, "hashing keeps the cpu at or below 45% once a game starts during it");

  bool found = false;
  const auto scan = [&] {
    return timed([&] {
      if (blox7::update::NeedsVoiceLibrary(big)) found = true;
    });
  };
  const Run scan_free = fastest(scan);
  game.start();
  const Run scan_game = scan();
  game.stop();
  const Run scan_after = fastest(scan);
  check(!found, "the library scan finds no voice library in plain bytes");
  check_paced("scanning 128 MiB for the voice library", scan_free, scan_game, scan_after);

  const fs::path archive = root / "base.apk";
  write_stored_zip(archive, "assets/big.bin", 64 * kMiB);
  std::string error;
  std::size_t files = 0;
  const auto extract = [&] {
    fs::remove_all(root / "out");
    return timed([&] {
      if (!blox7::update::ExtractZipPrefix(archive, "assets/", root / "out", 128 * kMiB, &files, &error) || files != 1)
        std::printf("     extraction failed: %s\n", error.c_str());
    });
  };
  const Run zip_free = fastest(extract);
  game.start();
  const Run zip_game = extract();
  game.stop();
  check(fs::file_size(root / "out/big.bin") == 64 * kMiB, "extraction during a game writes the whole entry");
  check_paced("extracting 64 MiB", zip_free, zip_game, fastest(extract));

  const std::string seen = updater_output(root, "Local\\Blox7GamePaceTest-" + std::to_string(getpid()));
  check(seen == "hashed\n", "an updater that can see games prints no warning");
  const std::string missing = updater_output(root, "Local\\Blox7GamePaceMissing-" + std::to_string(getpid()));
  std::printf("     an updater given a game event that does not exist printed: %s", missing.c_str());
  check(missing.find("[native-updater] warning: cannot see when Blox7 runs a game (error 2), updates run at full "
                     "speed during games\n") != std::string::npos &&
            missing.find("hashed\n") != std::string::npos,
        "an updater that cannot open the game event says so");

  fs::remove_all(root);
  std::printf(g_failed ? "FAILED\n" : "ok\n");
  return g_failed;
}
