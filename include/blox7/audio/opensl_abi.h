#ifndef BLOX7_AUDIO_OPENSL_ABI_H_
#define BLOX7_AUDIO_OPENSL_ABI_H_

#include <cstdint>

#include <SLES/OpenSLES.h>
#include <SLES/OpenSLES_Android.h>
#define BLOX7_OPENSL_API_ENTRY SLAPIENTRY

namespace blox7::audio::opensl_abi {

using Result = SLresult;
using Uint32 = SLuint32;
using AndroidSimpleBufferQueue = SLAndroidSimpleBufferQueueItf;
using AndroidSimpleBufferQueueTable = struct SLAndroidSimpleBufferQueueItf_;
using AndroidSimpleBufferQueueState = SLAndroidSimpleBufferQueueState;
using AndroidSimpleBufferQueueCallback = slAndroidSimpleBufferQueueCallback;

inline constexpr Result kResultSuccess = SL_RESULT_SUCCESS;
inline constexpr Result kResultPreconditionsViolated =
    SL_RESULT_PRECONDITIONS_VIOLATED;
inline constexpr Result kResultParameterInvalid = SL_RESULT_PARAMETER_INVALID;
inline constexpr Result kResultMemoryFailure = SL_RESULT_MEMORY_FAILURE;
inline constexpr Result kResultResourceError = SL_RESULT_RESOURCE_ERROR;
inline constexpr Result kResultIoError = SL_RESULT_IO_ERROR;
inline constexpr Result kResultBufferInsufficient =
    SL_RESULT_BUFFER_INSUFFICIENT;
inline constexpr Result kResultFeatureUnsupported =
    SL_RESULT_FEATURE_UNSUPPORTED;
inline constexpr Result kResultInternalError = SL_RESULT_INTERNAL_ERROR;

}  // namespace blox7::audio::opensl_abi

#endif  // BLOX7_AUDIO_OPENSL_ABI_H_
