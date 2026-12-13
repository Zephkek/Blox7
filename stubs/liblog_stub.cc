#include <array>
#include <atomic>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>

#include "blox7/platform/android_log_observer.h"

enum AndroidLogPriority {
  ANDROID_LOG_UNKNOWN = 0,
  ANDROID_LOG_DEFAULT,
  ANDROID_LOG_VERBOSE,
  ANDROID_LOG_DEBUG,
  ANDROID_LOG_INFO,
  ANDROID_LOG_WARN,
  ANDROID_LOG_ERROR,
  ANDROID_LOG_FATAL,
  ANDROID_LOG_SILENT,
};

static const char* PriorityChar(int prio) {
  switch (prio) {
    case ANDROID_LOG_VERBOSE: return "V";
    case ANDROID_LOG_DEBUG:   return "D";
    case ANDROID_LOG_INFO:    return "I";
    case ANDROID_LOG_WARN:    return "W";
    case ANDROID_LOG_ERROR:   return "E";
    case ANDROID_LOG_FATAL:   return "F";
    default:                  return "?";
  }
}

namespace {

std::array<std::atomic<Blox7AndroidLogObserver>, 2> g_log_observers{};

void NotifyObservers(int priority, const char* tag, const char* message) {
  for (const auto& slot : g_log_observers) {
    const Blox7AndroidLogObserver observer =
        slot.load(std::memory_order_acquire);
    if (observer != nullptr) {
      observer(priority, tag, message);
    }
  }
}

}  // namespace

extern "C" {

bool blox7_android_log_add_observer(Blox7AndroidLogObserver observer) {
  for (auto& slot : g_log_observers) {
    Blox7AndroidLogObserver none = nullptr;
    if (slot.compare_exchange_strong(none, observer)) {
      return true;
    }
  }
  return false;
}

void blox7_android_log_remove_observer(Blox7AndroidLogObserver observer) {
  for (auto& slot : g_log_observers) {
    Blox7AndroidLogObserver held = observer;
    slot.compare_exchange_strong(held, nullptr);
  }
}

int __android_log_print(int prio, const char* tag, const char* fmt, ...) {
  va_list args;
  va_start(args, fmt);
  va_list observer_args;
  va_copy(observer_args, args);
  char line[64 + 4096] = {};
  char* message = line + 64;
  int length = 0;
  if (fmt != nullptr) {
    length = vsnprintf(message, 4096, fmt, observer_args);
  }
  va_end(observer_args);
  char prefix[64];
  const int prefix_length = snprintf(prefix, sizeof(prefix), "[%s/%s] ",
                                     PriorityChar(prio), tag ? tag : "?");
  int ret = 0;
  if (length >= 0 && length < 4096 && prefix_length > 0 &&
      prefix_length < static_cast<int>(sizeof(prefix)) && !ferror(stderr)) {
    char* start = message - prefix_length;
    memcpy(start, prefix, prefix_length);
    message[length] = '\n';
    const size_t size = static_cast<size_t>(prefix_length + length + 1);
    const bool written = fwrite(start, 1, size, stderr) == size;
    message[length] = 0;
    if (fmt != nullptr) ret = written ? length : -1;
  } else {
    fprintf(stderr, "[%s/%s] ", PriorityChar(prio), tag ? tag : "?");
    ret = fmt != nullptr ? vfprintf(stderr, fmt, args) : 0;
    fprintf(stderr, "\n");
  }
  va_end(args);
  NotifyObservers(prio, tag, message);
  return ret;
}

int __android_log_write(int prio, const char* tag, const char* text) {
  const int result = fprintf(stderr, "[%s/%s] %s\n", PriorityChar(prio),
                             tag ? tag : "?", text ? text : "");
  NotifyObservers(prio, tag, text ? text : "");
  return result;
}

void __android_log_assert(const char* cond, const char* tag,
                           const char* fmt, ...) {
  fprintf(stderr, "[F/%s] Assert failed: %s\n", tag ? tag : "?",
          cond ? cond : "");
  if (fmt) {
    va_list args;
    va_start(args, fmt);
    vfprintf(stderr, fmt, args);
    va_end(args);
    fprintf(stderr, "\n");
  }
  __builtin_trap();
}

int __android_log_buf_write(int, int prio, const char* tag,
                             const char* text) {
  return __android_log_write(prio, tag, text);
}

}  // extern "C"
