#include <SDL3/SDL.h>
#include <SLES/OpenSLES.h>
#include <SLES/OpenSLES_Android.h>

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

#include "blox7/audio/sdl_audio_sink.h"

namespace {

int g_failures = 0;
std::atomic<int> g_played{0};
std::int16_t g_silence[480 * 2] = {};

void Expect(bool ok, const std::string& what) {
  std::printf("%s  %s\n", ok ? "ok  " : "FAIL", what.c_str());
  if (!ok) ++g_failures;
}

struct Player {
  SLObjectItf object = nullptr;
  SLPlayItf play = nullptr;
  SLVolumeItf volume = nullptr;
  SLAndroidSimpleBufferQueueItf queue = nullptr;
};

void Played(SLAndroidSimpleBufferQueueItf queue, void*) {
  g_played.fetch_add(1);
  (*queue)->Enqueue(queue, g_silence, sizeof g_silence);
}

bool Open(SLEngineItf engine, SLObjectItf mix, Player* player) {
  SLDataLocator_AndroidSimpleBufferQueue locator{
      SL_DATALOCATOR_ANDROIDSIMPLEBUFFERQUEUE, 4};
  SLDataFormat_PCM format{SL_DATAFORMAT_PCM,
                          2,
                          SL_SAMPLINGRATE_48,
                          SL_PCMSAMPLEFORMAT_FIXED_16,
                          SL_PCMSAMPLEFORMAT_FIXED_16,
                          SL_SPEAKER_FRONT_LEFT | SL_SPEAKER_FRONT_RIGHT,
                          SL_BYTEORDER_LITTLEENDIAN};
  SLDataSource source{&locator, &format};
  SLDataLocator_OutputMix output{SL_DATALOCATOR_OUTPUTMIX, mix};
  SLDataSink sink{&output, nullptr};
  const SLInterfaceID ids[] = {SL_IID_ANDROIDSIMPLEBUFFERQUEUE, SL_IID_VOLUME};
  const SLboolean needed[] = {SL_BOOLEAN_TRUE, SL_BOOLEAN_TRUE};
  if ((*engine)->CreateAudioPlayer(engine, &player->object, &source, &sink, 2,
                                   ids, needed) != SL_RESULT_SUCCESS) {
    return false;
  }
  SLObjectItf object = player->object;
  return (*object)->Realize(object, SL_BOOLEAN_FALSE) == SL_RESULT_SUCCESS &&
         (*object)->GetInterface(object, SL_IID_PLAY, &player->play) ==
             SL_RESULT_SUCCESS &&
         (*object)->GetInterface(object, SL_IID_VOLUME, &player->volume) ==
             SL_RESULT_SUCCESS &&
         (*object)->GetInterface(object, SL_IID_ANDROIDSIMPLEBUFFERQUEUE,
                                 &player->queue) == SL_RESULT_SUCCESS;
}

bool Play(const Player& player) {
  bool ok = (*player.queue)->RegisterCallback(player.queue, &Played,
                                              nullptr) == SL_RESULT_SUCCESS;
  for (int buffer = 0; buffer < 4; ++buffer) {
    ok = ok && (*player.queue)->Enqueue(player.queue, g_silence,
                                        sizeof g_silence) == SL_RESULT_SUCCESS;
  }
  return ok && (*player.play)->SetPlayState(
                   player.play, SL_PLAYSTATE_PLAYING) == SL_RESULT_SUCCESS;
}

void OverwriteFreedMemory() {
  std::vector<void*> blocks;
  for (int round = 0; round < 64; ++round) {
    for (std::size_t size = 16; size <= 4096; size += 16) {
      void* block = std::malloc(size);
      std::memset(block, 0xab, size);
      blocks.push_back(block);
    }
  }
  for (void* block : blocks) std::free(block);
}

bool Refused(const Player& player) {
  SLuint32 state = 0;
  SLmillibel level = 0;
  SLAndroidSimpleBufferQueueState queued{};
  constexpr SLresult kInvalid = SL_RESULT_PARAMETER_INVALID;
  return (*player.queue)->Enqueue(player.queue, g_silence, sizeof g_silence) ==
             kInvalid &&
         (*player.queue)->Clear(player.queue) == kInvalid &&
         (*player.queue)->GetState(player.queue, &queued) == kInvalid &&
         (*player.queue)->RegisterCallback(player.queue, nullptr, nullptr) ==
             kInvalid &&
         (*player.play)->SetPlayState(player.play, SL_PLAYSTATE_PLAYING) ==
             kInvalid &&
         (*player.play)->GetPlayState(player.play, &state) == kInvalid &&
         (*player.volume)->SetVolumeLevel(player.volume, 0) == kInvalid &&
         (*player.volume)->GetVolumeLevel(player.volume, &level) == kInvalid &&
         (*player.object)->GetState(player.object, &state) == kInvalid &&
         (*player.object)->Realize(player.object, SL_BOOLEAN_FALSE) == kInvalid;
}

}  // namespace

int main() {
  std::setvbuf(stdout, nullptr, _IONBF, 0);
  SDL_SetHint(SDL_HINT_AUDIO_DRIVER, "dummy");
  const bool ready = blox7::audio::InitializeSdlAudioSubsystem().ok();
  const char* driver = ready ? SDL_GetCurrentAudioDriver() : nullptr;
  if (driver == nullptr || std::string(driver) != "dummy") {
    std::printf("FAIL  no silent audio driver: %s\n", SDL_GetError());
    return 1;
  }
  SLObjectItf engine_object = nullptr;
  SLEngineItf engine = nullptr;
  SLObjectItf mix = nullptr;
  Player player;
  if (slCreateEngine(&engine_object, 0, nullptr, 0, nullptr, nullptr) !=
          SL_RESULT_SUCCESS ||
      (*engine_object)->Realize(engine_object, SL_BOOLEAN_FALSE) !=
          SL_RESULT_SUCCESS ||
      (*engine_object)->GetInterface(engine_object, SL_IID_ENGINE, &engine) !=
          SL_RESULT_SUCCESS ||
      (*engine)->CreateOutputMix(engine, &mix, 0, nullptr, nullptr) !=
          SL_RESULT_SUCCESS ||
      (*mix)->Realize(mix, SL_BOOLEAN_FALSE) != SL_RESULT_SUCCESS ||
      !Open(engine, mix, &player)) {
    std::printf("FAIL  no player: %s\n", SDL_GetError());
    return 1;
  }

  Expect(Play(player), "a player starts");
  for (int i = 0; i < 200 && g_played.load() < 5; ++i) SDL_Delay(10);
  Expect(g_played.load() >= 5, "and asks for more sound as it plays");

  (*player.object)->Destroy(player.object);
  OverwriteFreedMemory();
  Expect(Refused(player), "every call on a destroyed player is refused");
  (*player.object)->Destroy(player.object);
  Expect(true, "destroying it twice does nothing");

  bool clean = true;
  for (int round = 0; round < 40; ++round) {
    Player busy;
    clean = clean && Open(engine, mix, &busy) && Play(busy);
    if (!clean) break;
    std::atomic<bool> stop{false};
    std::atomic<int> calls{0};
    std::thread user([&] {
      while (!stop.load()) {
        SLAndroidSimpleBufferQueueState queued{};
        (*busy.queue)->Enqueue(busy.queue, g_silence, sizeof g_silence);
        (*busy.queue)->GetState(busy.queue, &queued);
        (*busy.volume)->SetVolumeLevel(busy.volume, -100);
        calls.fetch_add(1);
      }
    });
    while (calls.load() < 20) std::this_thread::yield();
    (*busy.object)->Destroy(busy.object);
    OverwriteFreedMemory();
    const int after = calls.load();
    while (calls.load() < after + 20) std::this_thread::yield();
    stop.store(true);
    user.join();
    clean = clean && Refused(busy);
  }
  Expect(clean, "40 players destroyed while another thread uses them");

  Player last;
  Expect(Open(engine, mix, &last) && Play(last), "a new player still works");
  (*engine_object)->Destroy(engine_object);
  OverwriteFreedMemory();
  SLuint32 state = 0;
  Expect(Refused(last) &&
             (*mix)->GetState(mix, &state) == SL_RESULT_PARAMETER_INVALID &&
             (*engine_object)->GetState(engine_object, &state) ==
                 SL_RESULT_PARAMETER_INVALID,
         "destroying the engine takes its player and mix with it");

  blox7::audio::ShutdownSdlAudioSubsystem();
  SDL_Quit();
  std::printf("%s\n", g_failures == 0 ? "ok" : "FAILED");
  return g_failures == 0 ? 0 : 1;
}
