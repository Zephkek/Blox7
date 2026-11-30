#include "compat/bionic_pthread_create_runtime.h"

#include "compat/bionic_abi_exports.h"

#include <errno.h>
#include <stdio.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cstring>
#include <limits>
#include <new>

namespace blox7::compat {
namespace {

struct ThreadStartContext {
  void* (*start_routine)(void*) = nullptr;
  void* argument = nullptr;
  NativeThreadInitializer initializer = nullptr;
};

std::atomic<NativeThreadInitializer> g_thread_initializer{nullptr};

bool RejectRealtimeScheduling(int policy) noexcept {
  const int base_policy = policy & ~SCHED_RESET_ON_FORK;
  if (base_policy != SCHED_FIFO && base_policy != SCHED_RR) {
    return false;
  }
  static std::atomic_flag logged = ATOMIC_FLAG_INIT;
  if (!logged.test_and_set(std::memory_order_relaxed)) {
    const int saved_errno = errno;
    fprintf(stderr, "  [scheduler] denied guest real-time scheduling (policy=%d): "
                    "keeping host scheduling to prevent RLIMIT_RTTIME SIGXCPU\n",
            policy);
    errno = saved_errno;
  }
  return true;
}

int GuestDetachState(const Blox7BionicPthreadAttr& source) noexcept {
  return (source.flags & kBlox7BionicAttrFlagDetached) != 0
             ? PTHREAD_CREATE_DETACHED
             : PTHREAD_CREATE_JOINABLE;
}

size_t GuestStackSize(const Blox7BionicPthreadAttr& source) noexcept {
  return source.stack_size != 0 ? source.stack_size
                                : kBionicLp64DefaultThreadStackSize;
}

int CopySupportedThreadAttributes(const Blox7BionicPthreadAttr& source,
                                  pthread_attr_t* destination) noexcept {
  int result =
      pthread_attr_setdetachstate(destination, GuestDetachState(source));
  if (result != 0) {
    return result;
  }

  result = pthread_attr_setguardsize(destination, source.guard_size);
  if (result != 0) {
    return result;
  }

  result = pthread_attr_setstacksize(destination, GuestStackSize(source));
  if (result != 0) {
    return result;
  }

  if (RejectRealtimeScheduling(source.sched_policy)) {
    return EPERM;
  }
  if (source.sched_policy != SCHED_OTHER) {
    result = pthread_attr_setschedpolicy(destination, source.sched_policy);
    if (result != 0) {
      return result;
    }
    sched_param scheduler_parameters{};
    scheduler_parameters.sched_priority = source.sched_priority;
    result = pthread_attr_setschedparam(destination, &scheduler_parameters);
    if (result != 0) {
      return result;
    }
    return pthread_attr_setinheritsched(destination, PTHREAD_EXPLICIT_SCHED);
  }

  return pthread_attr_setinheritsched(destination, PTHREAD_INHERIT_SCHED);
}

int CopyRequiredThreadAttributes(const Blox7BionicPthreadAttr& source,
                                 pthread_attr_t* destination) noexcept {
  int result =
      pthread_attr_setdetachstate(destination, GuestDetachState(source));
  if (result != 0) {
    return result;
  }

  return pthread_attr_setstacksize(destination, GuestStackSize(source));
}

int ConfigureHostSafeStackFallback(const Blox7BionicPthreadAttr* source,
                                   pthread_attr_t* destination) noexcept {
  size_t guest_stack_size = 0;
  if (source != nullptr) {
    int result =
        pthread_attr_setdetachstate(destination, GuestDetachState(*source));
    if (result != 0) {
      return result;
    }
    guest_stack_size = GuestStackSize(*source);
  }

  size_t host_default_stack_size = 0;
  int result = pthread_attr_getstacksize(destination, &host_default_stack_size);
  if (result != 0) {
    return result;
  }
  const size_t guest_floor =
      std::max(guest_stack_size, kBionicLp64FallbackThreadStackSize);
  return pthread_attr_setstacksize(
      destination,
      std::max(host_default_stack_size, guest_floor));
}

void* RunGuestThread(void* raw_context) noexcept {
  auto* context = static_cast<ThreadStartContext*>(raw_context);
  const ThreadStartContext values = *context;
  delete context;

  if (values.initializer != nullptr) {
    values.initializer();
  }
  return values.start_routine(values.argument);
}

}  // namespace

void ConfigureBionicPthreadThreadInitializer(
    NativeThreadInitializer initializer) noexcept {
  g_thread_initializer.store(initializer, std::memory_order_release);
}

int CreateBionicPthread(pthread_t* thread,
                        const Blox7BionicPthreadAttr* attr,
                        void* (*start_routine)(void*), void* argument) {
  if (thread == nullptr || start_routine == nullptr) {
    return EINVAL;
  }

  auto* context = new (std::nothrow) ThreadStartContext;
  if (context == nullptr) {
    return EAGAIN;
  }
  context->start_routine = start_routine;
  context->argument = argument;
  context->initializer = g_thread_initializer.load(std::memory_order_acquire);

  pthread_attr_t normalized_attr;
  const pthread_attr_t* host_attr = &normalized_attr;
  bool normalized_attr_initialized = false;
  int result = pthread_attr_init(&normalized_attr);
  if (result == 0) {
    normalized_attr_initialized = true;
    if (attr == nullptr) {
      result = pthread_attr_setstacksize(&normalized_attr,
                                         kBionicLp64DefaultThreadStackSize);
    } else {
      result = CopySupportedThreadAttributes(*attr, &normalized_attr);
    }
  }

  if (result == 0) {
    result = pthread_create(thread, host_attr, RunGuestThread, context);
  }
  if (normalized_attr_initialized) {
    pthread_attr_destroy(&normalized_attr);
  }

  if (result == EINVAL) {
    pthread_attr_t portable_attr;
    result = pthread_attr_init(&portable_attr);
    if (result == 0) {
      result = attr == nullptr
                   ? ConfigureHostSafeStackFallback(nullptr, &portable_attr)
                   : CopyRequiredThreadAttributes(*attr, &portable_attr);
      if (result == 0) {
        result =
            pthread_create(thread, &portable_attr, RunGuestThread, context);
      }
      pthread_attr_destroy(&portable_attr);
    }
  }

  if (result == EINVAL && attr != nullptr) {
    pthread_attr_t fallback_attr;
    result = pthread_attr_init(&fallback_attr);
    if (result == 0) {
      result = ConfigureHostSafeStackFallback(attr, &fallback_attr);
      if (result == 0) {
        result =
            pthread_create(thread, &fallback_attr, RunGuestThread, context);
      }
      pthread_attr_destroy(&fallback_attr);
    }
  }
  if (result != 0) {
    delete context;
  }
  return result;
}

}  // namespace blox7::compat

extern "C" int blox7_bionic_pthread_create(
    pthread_t* thread, const Blox7BionicPthreadAttr* attr,
    void* (*start_routine)(void*), void* argument) {
  return blox7::compat::CreateBionicPthread(thread, attr, start_routine,
                                               argument);
}

extern "C" int blox7_bionic_pthread_setschedparam(
    pthread_t thread, int policy, const struct sched_param* parameters) {
  if (blox7::compat::RejectRealtimeScheduling(policy)) {
    return EPERM;
  }
  return pthread_setschedparam(thread, policy, parameters);
}

extern "C" int blox7_bionic_sched_setscheduler(
    pid_t tid, int policy, const struct sched_param* parameters) {
  if (blox7::compat::RejectRealtimeScheduling(policy)) {
    errno = EPERM;
    return -1;
  }
  return sched_setscheduler(tid, policy, parameters);
}
