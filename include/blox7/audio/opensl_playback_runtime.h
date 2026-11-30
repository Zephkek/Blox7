#ifndef BLOX7_AUDIO_OPENSL_PLAYBACK_RUNTIME_H_
#define BLOX7_AUDIO_OPENSL_PLAYBACK_RUNTIME_H_

#include <cstdint>

#include "blox7/audio/opensl_runtime_abi.h"

#if defined(__GNUC__) || defined(__clang__)
#define BLOX7_OPENSL_EXPORT __attribute__((visibility("default")))
#else
#define BLOX7_OPENSL_EXPORT
#endif

#endif  // BLOX7_AUDIO_OPENSL_PLAYBACK_RUNTIME_H_
