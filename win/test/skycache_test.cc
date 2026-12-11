#include <dirent.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "libc_shim/vulkan_etc1_sky_transcoder.h"

namespace {

int g_failures = 0;

void Expect(bool ok, const std::string& what) {
  std::printf("%s  %s\n", ok ? "ok  " : "FAIL", what.c_str());
  if (!ok) ++g_failures;
}

void Put32(std::vector<unsigned char>* out, std::uint32_t value) {
  for (int shift = 0; shift < 32; shift += 8) out->push_back(static_cast<unsigned char>(value >> shift));
}

std::vector<unsigned char> Etc1Ktx(std::uint32_t size, std::uint32_t seed) {
  static const unsigned char kIdentifier[12] = {0xab, 0x4b, 0x54, 0x58, 0x20, 0x31, 0x31, 0xbb, 0x0d, 0x0a, 0x1a, 0x0a};
  std::vector<unsigned char> out(kIdentifier, kIdentifier + 12);
  std::uint32_t mips = 0;
  for (std::uint32_t edge = size; edge != 0; edge /= 2) ++mips;
  for (std::uint32_t value : {0x04030201u, 0u, 1u, 0u, 0x8d64u, 0x1907u, size, size, 0u, 0u, 1u, mips, 0u}) {
    Put32(&out, value);
  }
  for (std::uint32_t mip = 0; mip < mips; ++mip) {
    const std::uint32_t edge = size >> mip;
    const std::uint32_t bytes = ((edge + 3) / 4) * ((edge + 3) / 4) * 8;
    Put32(&out, bytes);
    for (std::uint32_t i = 0; i < bytes; ++i) {
      seed = seed * 1664525u + 1013904223u;
      out.push_back(static_cast<unsigned char>(seed >> 24));
    }
  }
  return out;
}

std::string KeptFile(const std::string& folder) {
  std::string found;
  if (DIR* dir = opendir(folder.c_str())) {
    while (const dirent* entry = readdir(dir)) {
      const std::string name = entry->d_name;
      if (name.size() > 4 && name.compare(name.size() - 4, 4, ".ktx") == 0) found = folder + "/" + name;
    }
    closedir(dir);
  }
  return found;
}

int Count(const std::string& folder) {
  int count = 0;
  if (DIR* dir = opendir(folder.c_str())) {
    while (const dirent* entry = readdir(dir)) count += entry->d_name[0] != '.';
    closedir(dir);
  }
  return count;
}

std::vector<unsigned char> Read(const std::string& path) {
  std::vector<unsigned char> out;
  if (std::FILE* file = std::fopen(path.c_str(), "rb")) {
    int c;
    while ((c = std::fgetc(file)) != EOF) out.push_back(static_cast<unsigned char>(c));
    std::fclose(file);
  }
  return out;
}

void Write(const std::string& path, const std::vector<unsigned char>& data) {
  if (std::FILE* file = std::fopen(path.c_str(), "wb")) {
    std::fwrite(data.data(), 1, data.size(), file);
    std::fclose(file);
  }
}

int Lines(const std::string& log, const std::string& text) {
  const std::vector<unsigned char> bytes = Read(log);
  const std::string all(bytes.begin(), bytes.end());
  int count = 0;
  for (std::size_t at = all.find(text); at != std::string::npos; at = all.find(text, at + 1)) ++count;
  return count;
}

std::vector<unsigned char> Open(const char* path, bool* kept) {
  std::vector<unsigned char> data;
  *kept = libc_shim::LoadKeptSkyTextureForVulkan(path, &data);
  if (!*kept) {
    data = Read(path);
    libc_shim::TranscodeEtc1SkyTextureForVulkan(path, &data);
  }
  return data;
}

}  // namespace

int main(int argc, char** argv) {
  if (argc < 2) {
    std::printf("usage: skycache_test <empty folder>\n");
    return 2;
  }
  const std::string root = argv[1];
  const std::string log = root + "/stderr.txt";
  std::FILE* captured = std::fopen(log.c_str(), "w");
  if (captured == nullptr || dup2(fileno(captured), 2) != 2) {
    std::printf("cannot capture stderr in %s\n", log.c_str());
    return 2;
  }
  for (const std::string& part : {"/android", "/graphics", "/payload", "/payload/assets", "/payload/assets/android",
                                  "/payload/assets/android/textures", "/payload/assets/android/textures/sky"}) {
    mkdir((root + part).c_str(), 0755);
  }
  setenv("BLOX7_ANDROID_CACHE_HOST_ROOT", (root + "/android").c_str(), 1);
  setenv("BLOX7_VULKAN_SHADER_CACHE_HOST_PATH", (root + "/graphics/shadercachevk.bin").c_str(), 1);
  const std::string kept_folder = root + "/graphics/sky-bc1";
  const std::string folder = root + "/payload/assets/android/textures/sky";
  const std::string sky = folder + "/sky512_bk.tex";
  const std::vector<unsigned char> etc1 = Etc1Ktx(256, 7);
  Write(sky, etc1);

  bool kept = true;
  const std::vector<unsigned char> first = Open(sky.c_str(), &kept);
  Expect(!kept && first.size() == etc1.size() && first != etc1, "the first open transcodes the ETC1 sky texture");
  const std::string file = KeptFile(kept_folder);
  Expect(!file.empty() && Read(file) == first, "the BC1 result is kept in Blox7's graphics cache folder");
  Expect(Count(root + "/android") == 0, "nothing is put in Roblox's own cache folder");
  Expect(Open(sky.c_str(), &kept) == first && kept, "the next open reads the kept file, not the ETC1 one");
  Expect(Open(sky.c_str(), &kept) == first && kept &&
             Lines(log, "Bundled sky textures for Vulkan come from the BC1 copies in " + kept_folder) == 1,
         "one log line says where the sky comes from, once a session");

  std::vector<unsigned char> marked = first;
  marked.back() ^= 0x5a;
  Write(file, marked);
  Expect(Open(sky.c_str(), &kept) == marked && kept, "nothing is transcoded while the kept file is there");

  std::vector<unsigned char> broken = first;
  broken[28] ^= 1;
  Write(file, broken);
  Expect(Open(sky.c_str(), &kept) == first && !kept && Read(file) == first,
         "a kept file with the wrong header is transcoded again and replaced");

  Write(file, std::vector<unsigned char>(first.begin(), first.end() - 1));
  Expect(Open(sky.c_str(), &kept) == first && !kept && Read(file) == first,
         "a short kept file is transcoded again and replaced");

  const std::vector<unsigned char> other = Etc1Ktx(256, 8);
  Write(sky, other);
  const std::vector<unsigned char> changed = Open(sky.c_str(), &kept);
  Expect(!kept && changed != first && changed != other && changed.size() == other.size(),
         "a changed payload file gets its own transcode");
  Expect(Count(kept_folder) == 1 && Read(KeptFile(kept_folder)) == changed,
         "and replaces the one kept for the old file, so the folder doesn't grow with every Roblox update");

  const std::string water = root + "/payload/assets/android/textures/normal.tex";
  Write(water, etc1);
  std::vector<unsigned char> plain = etc1;
  Expect(!libc_shim::LoadKeptSkyTextureForVulkan(water.c_str(), &plain) &&
             !libc_shim::TranscodeEtc1SkyTextureForVulkan(water.c_str(), &plain) && plain == etc1,
         "other textures are left alone");

  const char* kTranscoded = "Transcoded bundled ETC1 sky texture to BC1 for Vulkan";
  unsetenv("BLOX7_ANDROID_CACHE_HOST_ROOT");
  setenv("BLOX7_VULKAN_SHADER_CACHE_HOST_PATH", (root + "/missing/graphics/shadercachevk.bin").c_str(), 1);
  const std::string front = folder + "/sky512_ft.tex";
  Write(front, etc1);
  int transcodes = Lines(log, kTranscoded);
  Expect(Open(front.c_str(), &kept) == first && !kept && Open(front.c_str(), &kept) == first && kept &&
             Lines(log, kTranscoded) == transcodes + 1,
         "when the cache folder can't be written the transcode is kept in memory, the next open doesn't transcode "
         "again");
  Expect(Lines(log, "could not keep the BC1 sky textures in " + root + "/missing/graphics/sky-bc1") == 1,
         "and the log says why, once");

  unsetenv("BLOX7_VULKAN_SHADER_CACHE_HOST_PATH");
  const std::string down = folder + "/sky512_dn.tex";
  Write(down, etc1);
  transcodes = Lines(log, kTranscoded);
  Expect(Open(down.c_str(), &kept) == first && !kept && Open(down.c_str(), &kept) == first && kept &&
             Lines(log, kTranscoded) == transcodes + 1,
         "without a cache folder the transcode is kept in memory too");

  std::fflush(stderr);
  const std::vector<unsigned char> text = Read(log);
  std::printf("%s", std::string(text.begin(), text.end()).c_str());
  std::printf(g_failures ? "%d FAILED\n" : "all ok\n", g_failures);
  return g_failures ? 1 : 0;
}
