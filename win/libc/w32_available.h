#pragma once

#include <stdint.h>

struct W32Available {
  int64_t period = INT64_MIN;
  uint64_t current = UINT64_MAX, previous = UINT64_MAX;
};

constexpr int64_t kW32AvailableHoldNs = 2000000000;

inline uint64_t w32_available_next(W32Available* a, uint64_t windows, int64_t now_ns) {
  const int64_t period = now_ns / kW32AvailableHoldNs;
  if (period != a->period) {
    a->previous = period == a->period + 1 ? a->current : UINT64_MAX;
    a->current = UINT64_MAX;
    a->period = period;
  }
  if (windows < a->current) a->current = windows;
  return a->current < a->previous ? a->current : a->previous;
}
