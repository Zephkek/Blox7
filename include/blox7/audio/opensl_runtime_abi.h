#ifndef BLOX7_AUDIO_OPENSL_RUNTIME_ABI_H_
#define BLOX7_AUDIO_OPENSL_RUNTIME_ABI_H_

#include <cstdint>

#include "blox7/audio/opensl_abi.h"

namespace blox7::audio::opensl_abi {

using Boolean = SLboolean;
using Int16 = SLint16;
using Int32 = SLint32;
using Char = SLchar;
using Millibel = SLmillibel;
using Permille = SLpermille;
using InterfaceIdValue = struct SLInterfaceID_;
using InterfaceId = SLInterfaceID;
using Object = SLObjectItf;
using ObjectTable = struct SLObjectItf_;
using Engine = SLEngineItf;
using EngineTable = struct SLEngineItf_;
using Play = SLPlayItf;
using PlayTable = struct SLPlayItf_;
using Volume = SLVolumeItf;
using VolumeTable = struct SLVolumeItf_;
using BufferQueue = SLBufferQueueItf;
using BufferQueueTable = struct SLBufferQueueItf_;
using AndroidConfiguration = SLAndroidConfigurationItf;
using AndroidConfigurationTable = struct SLAndroidConfigurationItf_;
using ObjectCallback = slObjectCallback;
using PlayCallback = slPlayCallback;
using DataSource = SLDataSource;
using DataSink = SLDataSink;
using DataLocatorAndroidSimpleBufferQueue =
    SLDataLocator_AndroidSimpleBufferQueue;
using DataLocatorBufferQueue = SLDataLocator_BufferQueue;
using DataLocatorOutputMix = SLDataLocator_OutputMix;
using DataFormatPcm = SLDataFormat_PCM;
using EngineOption = SLEngineOption;
using JavaProxyObject = jobject;

inline constexpr Result kResultContentUnsupported =
    SL_RESULT_CONTENT_UNSUPPORTED;
inline constexpr Uint32 kObjectStateUnrealized = SL_OBJECT_STATE_UNREALIZED;
inline constexpr Uint32 kObjectStateRealized = SL_OBJECT_STATE_REALIZED;
inline constexpr Uint32 kObjectStateSuspended = SL_OBJECT_STATE_SUSPENDED;
inline constexpr Uint32 kObjectIdEngine = SL_OBJECTID_ENGINE;
inline constexpr Uint32 kObjectIdAudioPlayer = SL_OBJECTID_AUDIOPLAYER;
inline constexpr Uint32 kObjectIdAudioRecorder = SL_OBJECTID_AUDIORECORDER;
inline constexpr Uint32 kObjectIdOutputMix = SL_OBJECTID_OUTPUTMIX;
inline constexpr Uint32 kPlayStateStopped = SL_PLAYSTATE_STOPPED;
inline constexpr Uint32 kPlayStatePaused = SL_PLAYSTATE_PAUSED;
inline constexpr Uint32 kPlayStatePlaying = SL_PLAYSTATE_PLAYING;
inline constexpr Uint32 kTimeUnknown = SL_TIME_UNKNOWN;
inline constexpr Uint32 kDataLocatorOutputMix = SL_DATALOCATOR_OUTPUTMIX;
inline constexpr Uint32 kDataLocatorBufferQueue = SL_DATALOCATOR_BUFFERQUEUE;
inline constexpr Uint32 kDataLocatorAndroidSimpleBufferQueue =
    SL_DATALOCATOR_ANDROIDSIMPLEBUFFERQUEUE;
inline constexpr Uint32 kDataFormatPcm = SL_DATAFORMAT_PCM;
inline constexpr Uint32 kByteOrderBigEndian = SL_BYTEORDER_BIGENDIAN;
inline constexpr Uint32 kByteOrderLittleEndian = SL_BYTEORDER_LITTLEENDIAN;
inline constexpr Uint32 kPcmSampleFormatFixed8 = SL_PCMSAMPLEFORMAT_FIXED_8;
inline constexpr Uint32 kPcmSampleFormatFixed16 = SL_PCMSAMPLEFORMAT_FIXED_16;
inline constexpr Uint32 kPcmSampleFormatFixed32 = SL_PCMSAMPLEFORMAT_FIXED_32;
inline constexpr Uint32 kSpeakerFrontLeft = SL_SPEAKER_FRONT_LEFT;
inline constexpr Uint32 kSpeakerFrontRight = SL_SPEAKER_FRONT_RIGHT;
inline constexpr Uint32 kSpeakerFrontCenter = SL_SPEAKER_FRONT_CENTER;
inline constexpr Boolean kBooleanFalse = SL_BOOLEAN_FALSE;
inline constexpr Boolean kBooleanTrue = SL_BOOLEAN_TRUE;

inline const void* DataSourceLocator(const DataSource& source) {
  return source.pLocator;
}

inline const void* DataSourceFormat(const DataSource& source) {
  return source.pFormat;
}

inline const void* DataSinkLocator(const DataSink& sink) {
  return sink.pLocator;
}

inline Uint32 QueueLocatorType(
    const DataLocatorAndroidSimpleBufferQueue& locator) {
  return locator.locatorType;
}

inline Uint32 QueueLocatorCapacity(
    const DataLocatorAndroidSimpleBufferQueue& locator) {
  return locator.numBuffers;
}

inline Uint32 OutputMixLocatorType(const DataLocatorOutputMix& locator) {
  return locator.locatorType;
}

inline Object OutputMixObject(const DataLocatorOutputMix& locator) {
  return locator.outputMix;
}

inline Uint32 PcmFormatType(const DataFormatPcm& format) {
  return format.formatType;
}

inline Uint32 PcmChannelCount(const DataFormatPcm& format) {
  return format.numChannels;
}

inline Uint32 PcmSampleRateMillihertz(const DataFormatPcm& format) {
  return format.samplesPerSec;
}

inline Uint32 PcmBitsPerSample(const DataFormatPcm& format) {
  return format.bitsPerSample;
}

inline Uint32 PcmContainerSize(const DataFormatPcm& format) {
  return format.containerSize;
}

inline Uint32 PcmChannelMask(const DataFormatPcm& format) {
  return format.channelMask;
}

inline Uint32 PcmEndianness(const DataFormatPcm& format) {
  return format.endianness;
}

inline constexpr const char kAndroidPlaybackStreamTypeKey[] =
    "androidPlaybackStreamType";
inline constexpr const char kAndroidPerformanceModeKey[] =
    "androidPerformanceMode";
inline constexpr Int32 kAndroidStreamMedia = 3;
inline constexpr Uint32 kAndroidPerformanceNone = 0;

}  // namespace blox7::audio::opensl_abi

#endif  // BLOX7_AUDIO_OPENSL_RUNTIME_ABI_H_
