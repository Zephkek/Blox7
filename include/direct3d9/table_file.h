#ifndef BLOX7_DIRECT3D9_TABLE_FILE_H_
#define BLOX7_DIRECT3D9_TABLE_FILE_H_

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#ifdef __cplusplus
#define B9SH_STATIC_ASSERT(cond, text) static_assert(cond, text)
#else
#define B9SH_STATIC_ASSERT(cond, text) _Static_assert(cond, text)
#endif

#define B9SH_CACHE_DIR "graphics/d3d9-shaders"
#define B9SH_FILE_SUFFIX ".b9sh"

#define B9SH_MAGIC 0x48533942u
#define B9SH_VERSION 2u
#define B9SH_REVISION 8u
#define B9SH_LAYOUT 0x00080040u
#define B9SH_HASHED_FROM 32u

#define B9SH_CHECK_OK 0
#define B9SH_CHECK_SIZE 1
#define B9SH_CHECK_MAGIC 2
#define B9SH_CHECK_VERSION 3
#define B9SH_CHECK_LAYOUT 4
#define B9SH_CHECK_HASH 5
#define B9SH_CHECK_BUILD 6

typedef struct B9ShFile {
  uint32_t magic;
  uint32_t version;
  uint32_t header_bytes;
  uint32_t layout;
  uint64_t file_bytes;
  uint64_t content_hash;
  char roblox_build_id[48];
  char roblox_version[32];
  uint32_t made_from[6];
  uint32_t revision;
  uint32_t rest[29];
} B9ShFile;

B9SH_STATIC_ASSERT(sizeof(B9ShFile) == 256, "B9ShFile is 256 bytes");
B9SH_STATIC_ASSERT(offsetof(B9ShFile, content_hash) == 24, "content_hash at 24");
B9SH_STATIC_ASSERT(offsetof(B9ShFile, roblox_build_id) == B9SH_HASHED_FROM, "the hash starts at the build id");
B9SH_STATIC_ASSERT(offsetof(B9ShFile, revision) == 136, "revision at 136");

#define B9SH_P1 0x9E3779B185EBCA87ull
#define B9SH_P2 0xC2B2AE3D27D4EB4Full
#define B9SH_P3 0x165667B19E3779F9ull
#define B9SH_P4 0x85EBCA77C2B2AE63ull
#define B9SH_P5 0x27D4EB2F165667C5ull

static inline uint64_t b9sh_rotl(uint64_t x, unsigned r) { return (x << r) | (x >> (64u - r)); }

static inline uint64_t b9sh_read64(const uint8_t* p) {
  uint64_t v;
  memcpy(&v, p, sizeof v);
  return v;
}

static inline uint32_t b9sh_read32(const uint8_t* p) {
  uint32_t v;
  memcpy(&v, p, sizeof v);
  return v;
}

static inline uint64_t b9sh_round(uint64_t acc, uint64_t input) {
  acc += input * B9SH_P2;
  acc = b9sh_rotl(acc, 31);
  return acc * B9SH_P1;
}

static inline uint64_t b9sh_merge(uint64_t acc, uint64_t value) {
  acc ^= b9sh_round(0, value);
  return acc * B9SH_P1 + B9SH_P4;
}

static inline uint64_t b9sh_xxh64(const void* data, uint64_t size, uint64_t seed) {
  const uint8_t* p = (const uint8_t*)data;
  const uint8_t* const end = p + size;
  uint64_t h;
  if (size >= 32) {
    const uint8_t* const limit = end - 32;
    uint64_t v1 = seed + B9SH_P1 + B9SH_P2;
    uint64_t v2 = seed + B9SH_P2;
    uint64_t v3 = seed;
    uint64_t v4 = seed - B9SH_P1;
    do {
      v1 = b9sh_round(v1, b9sh_read64(p));
      v2 = b9sh_round(v2, b9sh_read64(p + 8));
      v3 = b9sh_round(v3, b9sh_read64(p + 16));
      v4 = b9sh_round(v4, b9sh_read64(p + 24));
      p += 32;
    } while (p <= limit);
    h = b9sh_rotl(v1, 1) + b9sh_rotl(v2, 7) + b9sh_rotl(v3, 12) + b9sh_rotl(v4, 18);
    h = b9sh_merge(h, v1);
    h = b9sh_merge(h, v2);
    h = b9sh_merge(h, v3);
    h = b9sh_merge(h, v4);
  } else {
    h = seed + B9SH_P5;
  }
  h += size;
  while (end - p >= 8) {
    h ^= b9sh_round(0, b9sh_read64(p));
    h = b9sh_rotl(h, 27) * B9SH_P1 + B9SH_P4;
    p += 8;
  }
  if (end - p >= 4) {
    h ^= (uint64_t)b9sh_read32(p) * B9SH_P1;
    h = b9sh_rotl(h, 23) * B9SH_P2 + B9SH_P3;
    p += 4;
  }
  while (p < end) {
    h ^= (uint64_t)*p * B9SH_P5;
    h = b9sh_rotl(h, 11) * B9SH_P1;
    ++p;
  }
  h ^= h >> 33;
  h *= B9SH_P2;
  h ^= h >> 29;
  h *= B9SH_P3;
  h ^= h >> 32;
  return h;
}

static inline int b9sh_same_build(const B9ShFile* table, const char* build_id) {
  return strncmp(table->roblox_build_id, build_id, sizeof table->roblox_build_id) == 0;
}

static inline int b9sh_check(const void* file, uint64_t size, const char* build_id) {
  const B9ShFile* const table = (const B9ShFile*)file;
  if (file == NULL || size < sizeof(B9ShFile))
    return B9SH_CHECK_SIZE;
  if (((uintptr_t)file & 7u) != 0u)
    return B9SH_CHECK_LAYOUT;
  if (table->magic != B9SH_MAGIC)
    return B9SH_CHECK_MAGIC;
  if (table->version != B9SH_VERSION)
    return B9SH_CHECK_VERSION;
  if (table->header_bytes != sizeof(B9ShFile) || table->layout != B9SH_LAYOUT)
    return B9SH_CHECK_LAYOUT;
  if (table->file_bytes != size)
    return B9SH_CHECK_SIZE;
  if (b9sh_xxh64((const uint8_t*)file + B9SH_HASHED_FROM, size - B9SH_HASHED_FROM, 0) != table->content_hash)
    return B9SH_CHECK_HASH;
  if (build_id != NULL && !b9sh_same_build(table, build_id))
    return B9SH_CHECK_BUILD;
  return B9SH_CHECK_OK;
}

#endif
