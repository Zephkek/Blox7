#ifndef BLOX7_PLATFORM_SDL_GAMEPAD_MANAGER_H_
#define BLOX7_PLATFORM_SDL_GAMEPAD_MANAGER_H_

#include <SDL3/SDL_gamepad.h>
#include <SDL3/SDL_mutex.h>

#include <array>
#include <atomic>
#include <cstdint>
#include <map>
#include <mutex>
#include <thread>
#include <vector>

#include "blox7/platform/platform_runtime.h"

namespace blox7 {
namespace platform {

class SdlGamepadManager final {
 public:
  using EventFn = void (*)(void*, const PlatformEvent&);

  ~SdlGamepadManager();
  SdlGamepadManager() = default;
  SdlGamepadManager(const SdlGamepadManager&) = delete;
  SdlGamepadManager& operator=(const SdlGamepadManager&) = delete;

  Status Initialize(void* context, EventFn emit);
  void Shutdown();
  bool HandleEvent(const PlatformEvent& event);
  void ResendState();

 private:
  struct Pad {
    SDL_Gamepad* gamepad = nullptr;
    std::array<std::uint8_t, SDL_GAMEPAD_BUTTON_COUNT> letters = {};
  };
  struct Change {
    SDL_JoystickID id = 0;
    bool connected = false;
    bool remapped = false;
  };

  void Run();
  void Read();
  void Apply(const Change& change);
  void Open(SDL_JoystickID id);
  void Remove(SDL_JoystickID id);
  void Describe(SDL_JoystickID id, SDL_Gamepad* gamepad, bool remapped);
  void EmitState(SDL_JoystickID id, const Pad& pad);
  void Emit(PlatformEventPayload payload);

  std::mutex mutex_;
  std::map<SDL_JoystickID, Pad> pads_;
  std::vector<Change> changes_;
  std::atomic<bool> resend_{false};
  std::atomic<bool> stop_{false};
  SDL_Semaphore* wake_ = nullptr;
  std::thread thread_;
  int slow_reads_ = 0;
  void* context_ = nullptr;
  EventFn emit_ = nullptr;
  bool initialized_ = false;
};

class SdlGamepadWarmup final {
 public:
  ~SdlGamepadWarmup();
  SdlGamepadWarmup() = default;
  SdlGamepadWarmup(const SdlGamepadWarmup&) = delete;
  SdlGamepadWarmup& operator=(const SdlGamepadWarmup&) = delete;

  void Start();
  void Release();

 private:
  bool started_ = false;
  bool held_ = false;
};

}  // namespace platform
}  // namespace blox7

#endif  // BLOX7_PLATFORM_SDL_GAMEPAD_MANAGER_H_
