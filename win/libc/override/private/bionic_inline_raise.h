#pragma once

#include <pthread.h>
#include <signal.h>
#include <sys/cdefs.h>

static inline __always_inline void inline_raise(int sig, void* value = nullptr) {
  sigval_t payload;
  payload.sival_ptr = value;
  pthread_sigqueue(pthread_self(), sig, payload);
}
