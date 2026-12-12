#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "w32_kernel.h"

namespace {

W32_SRWLOCK g_lock;
char** g_list;
size_t g_room;

struct Lock {
  Lock() { w32.AcquireSRWLockExclusive(&g_lock); }
  ~Lock() { w32.ReleaseSRWLockExclusive(&g_lock); }
};

char** current() { return __atomic_load_n(&environ, __ATOMIC_ACQUIRE); }

char* at(char** list, size_t i) { return __atomic_load_n(&list[i], __ATOMIC_ACQUIRE); }

const char* value_of(const char* entry, const char* name, size_t length) {
  return strncmp(entry, name, length) == 0 && entry[length] == '=' ? entry + length + 1 : nullptr;
}

size_t name_length(const char* name) {
  const size_t n = name ? strcspn(name, "=") : 0;
  return n && !name[n] ? n : 0;
}

size_t count_of(char** list) {
  size_t n = 0;
  while (list && list[n]) n++;
  return n;
}

bool publish(char** from, size_t count, const char* skip, size_t length, size_t room) {
  auto** list = static_cast<char**>(calloc(room, sizeof(char*)));
  if (!list) return false;
  size_t n = 0;
  for (size_t i = 0; i < count; i++)
    if (!skip || !value_of(from[i], skip, length)) list[n++] = from[i];
  g_list = list;
  g_room = room;
  __atomic_store_n(&environ, list, __ATOMIC_RELEASE);
  return true;
}

int put(char* entry, size_t length) {
  char** list = current();
  const size_t count = count_of(list);
  size_t first = 0, same = 0;
  for (size_t i = 0; i < count; i++)
    if (value_of(list[i], entry, length) && !same++) first = i;
  if (same == 1) {
    __atomic_store_n(&list[first], entry, __ATOMIC_RELEASE);
    return 0;
  }
  if (list != g_list || same || count + 2 > g_room) {
    if (!publish(list, count, same ? entry : nullptr, length, count * 2 + 64)) return -1;
    list = g_list;
  }
  __atomic_store_n(&list[count_of(list)], entry, __ATOMIC_RELEASE);
  return 0;
}

}  // namespace

extern "C" char* getenv(const char* name) {
  char** list = current();
  const size_t length = strcspn(name, "=");
  if (!list) return nullptr;
  for (size_t i = 0; const char* entry = at(list, i); i++)
    if (const char* value = value_of(entry, name, length)) return const_cast<char*>(value);
  return nullptr;
}

extern "C" int setenv(const char* name, const char* value, int overwrite) {
  const size_t length = name_length(name), size = length ? strlen(value) : 0;
  if (!length) {
    errno = EINVAL;
    return -1;
  }
  Lock lock;
  if (!overwrite && getenv(name)) return 0;
  char* entry = static_cast<char*>(malloc(length + size + 2));
  if (!entry) return -1;
  memcpy(entry, name, length);
  entry[length] = '=';
  memcpy(entry + length + 1, value, size + 1);
  return put(entry, length);
}

extern "C" int putenv(char* entry) {
  const size_t length = strcspn(entry, "=");
  if (!length || !entry[length]) {
    errno = EINVAL;
    return -1;
  }
  Lock lock;
  return put(entry, length);
}

extern "C" int unsetenv(const char* name) {
  const size_t length = name_length(name);
  if (!length) {
    errno = EINVAL;
    return -1;
  }
  Lock lock;
  if (!getenv(name)) return 0;
  char** list = current();
  const size_t count = count_of(list);
  return publish(list, count, name, length, count + 64) ? 0 : -1;
}

extern "C" int clearenv() {
  Lock lock;
  return publish(nullptr, 0, nullptr, 0, 64) ? 0 : -1;
}
