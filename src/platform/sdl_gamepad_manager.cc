#include "blox7/platform/sdl_gamepad_manager.h"

#include <SDL3/SDL_init.h>
#include <SDL3/SDL_timer.h>
#include <pthread.h>

#include <cstdio>
#include <limits>
#include <utility>

extern "C" void __w32_follow_input_priority(void);

namespace blox7 {
namespace platform {
namespace {

constexpr Sint32 kReadEveryMs = 4;
constexpr Sint32 kReadWithoutPadsEveryMs = 100;
constexpr std::uint64_t kSlowReadNs = 50000000;
constexpr int kSlowReadsInLog = 20;

static_assert(SDL_GAMEPAD_BUTTON_COUNT <= 32);
static_assert(SDL_GAMEPAD_AXIS_COUNT <= 32);

GamepadFamily Family(SDL_Gamepad* gamepad) {
  switch (SDL_GetGamepadType(gamepad)) {
    case SDL_GAMEPAD_TYPE_XBOX360:
    case SDL_GAMEPAD_TYPE_XBOXONE:
      return GamepadFamily::kXbox;
    case SDL_GAMEPAD_TYPE_PS3:
    case SDL_GAMEPAD_TYPE_PS4:
      return GamepadFamily::kPlayStation4;
    case SDL_GAMEPAD_TYPE_PS5:
      return GamepadFamily::kPlayStation5;
    default:
      return GamepadFamily::kUnknown;
  }
}

std::uint8_t ButtonByLetter(SDL_Gamepad* gamepad, int button) {
  const auto index = static_cast<std::uint8_t>(button);
  switch (SDL_GetGamepadType(gamepad)) {
    case SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_LEFT:
    case SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_RIGHT:
      return index;
    default:
      break;
  }
  switch (SDL_GetGamepadButtonLabel(gamepad,
                                    static_cast<SDL_GamepadButton>(button))) {
    case SDL_GAMEPAD_BUTTON_LABEL_A:
      return SDL_GAMEPAD_BUTTON_SOUTH;
    case SDL_GAMEPAD_BUTTON_LABEL_B:
      return SDL_GAMEPAD_BUTTON_EAST;
    case SDL_GAMEPAD_BUTTON_LABEL_X:
      return SDL_GAMEPAD_BUTTON_WEST;
    case SDL_GAMEPAD_BUTTON_LABEL_Y:
      return SDL_GAMEPAD_BUTTON_NORTH;
    default:
      return index;
  }
}

bool ValidId(std::int64_t id) {
  return id > 0 && id <= std::numeric_limits<SDL_JoystickID>::max();
}

}  // namespace

SdlGamepadManager::~SdlGamepadManager() { Shutdown(); }

Status SdlGamepadManager::Initialize(void* context, EventFn emit) {
  if (initialized_ || emit == nullptr) {
    return Status::Error(StatusCode::kFailedPrecondition,
                         "gamepad owner is already initialized or has no sink");
  }
  if (!SDL_InitSubSystem(SDL_INIT_GAMEPAD)) {
    return Status::Error(
        StatusCode::kPlatformError,
        std::string("SDL gamepad initialization failed: ") + SDL_GetError());
  }
  initialized_ = true;
  context_ = context;
  emit_ = emit;
  SDL_SetGamepadEventsEnabled(true);
  int count = 0;
  SDL_JoystickID* ids = SDL_GetGamepads(&count);
  if (ids == nullptr) {
    const std::string error = SDL_GetError();
    Shutdown();
    return Status::Error(StatusCode::kPlatformError,
                         "SDL gamepad enumeration failed: " + error);
  }
  wake_ = SDL_CreateSemaphore(0);
  if (wake_ == nullptr) {
    const std::string error = SDL_GetError();
    SDL_free(ids);
    Shutdown();
    return Status::Error(StatusCode::kPlatformError,
                         "SDL gamepad semaphore failed: " + error);
  }
  for (int index = 0; index < count; ++index) {
    Open(ids[index]);
  }
  SDL_free(ids);
  thread_ = std::thread(&SdlGamepadManager::Run, this);
  return Status::Ok();
}

void SdlGamepadManager::Shutdown() {
  if (!initialized_) {
    return;
  }
  if (thread_.joinable()) {
    stop_.store(true);
    SDL_SignalSemaphore(wake_);
    thread_.join();
    stop_.store(false);
  }
  while (!pads_.empty()) {
    Remove(pads_.begin()->first);
  }
  SDL_DestroySemaphore(wake_);
  wake_ = nullptr;
  changes_.clear();
  resend_.store(false);
  slow_reads_ = 0;
  emit_ = nullptr;
  context_ = nullptr;
  initialized_ = false;
  SDL_QuitSubSystem(SDL_INIT_GAMEPAD);
}

void SdlGamepadManager::Run() {
  pthread_setname_np(pthread_self(), "Gamepads");
  std::vector<Change> changes;
  while (!stop_.load()) {
    __w32_follow_input_priority();
    {
      std::lock_guard<std::mutex> lock(mutex_);
      changes.swap(changes_);
    }
    for (const Change& change : changes) {
      Apply(change);
    }
    changes.clear();
    if (resend_.exchange(false)) {
      for (const auto& entry : pads_) {
        EmitState(entry.first, entry.second);
      }
    }
    Read();
    SDL_WaitSemaphoreTimeout(
        wake_, pads_.empty() ? kReadWithoutPadsEveryMs : kReadEveryMs);
  }
}

void SdlGamepadManager::Read() {
  const std::uint64_t started = SDL_GetTicksNS();
  SDL_UpdateJoysticks();
  const std::uint64_t took = SDL_GetTicksNS() - started;
  if (took >= kSlowReadNs && slow_reads_ < kSlowReadsInLog) {
    ++slow_reads_;
    std::fprintf(stderr, "  [gamepad] looking for controllers took %llu ms\n",
                 static_cast<unsigned long long>(took / 1000000));
  }
}

void SdlGamepadManager::Emit(PlatformEventPayload payload) {
  if (emit_ != nullptr) {
    emit_(context_, {SDL_GetTicksNS(), std::move(payload)});
  }
}

void SdlGamepadManager::Describe(SDL_JoystickID id, SDL_Gamepad* gamepad,
                                 bool remapped) {
  Pad pad;
  pad.gamepad = gamepad;
  GamepadDescriptor descriptor;
  descriptor.family = Family(gamepad);
  const char* name = SDL_GetGamepadName(gamepad);
  descriptor.name = name != nullptr ? name : "Unknown gamepad";
  for (int button = 0; button < SDL_GAMEPAD_BUTTON_COUNT; ++button) {
    pad.letters[button] = ButtonByLetter(gamepad, button);
    if (SDL_GamepadHasButton(gamepad, static_cast<SDL_GamepadButton>(button))) {
      descriptor.buttons |= std::uint32_t{1} << pad.letters[button];
    }
  }
  for (int axis = 0; axis < SDL_GAMEPAD_AXIS_COUNT; ++axis) {
    if (SDL_GamepadHasAxis(gamepad, static_cast<SDL_GamepadAxis>(axis))) {
      descriptor.axes |= std::uint32_t{1} << axis;
    }
  }
  {
    std::lock_guard<std::mutex> lock(mutex_);
    pads_[id] = pad;
  }
  Emit(GamepadConnectionEvent{id, true, std::move(descriptor), remapped});
  EmitState(id, pad);
}

void SdlGamepadManager::Open(SDL_JoystickID id) {
  SDL_Gamepad* gamepad = SDL_OpenGamepad(id);
  if (gamepad == nullptr) {
    std::fprintf(stderr, "  [gamepad] cannot open SDL device %u: %s\n", id,
                 SDL_GetError());
    return;
  }
  Describe(id, gamepad, false);
}

void SdlGamepadManager::Remove(SDL_JoystickID id) {
  const auto found = pads_.find(id);
  if (found == pads_.end()) {
    return;
  }
  SDL_Gamepad* const gamepad = found->second.gamepad;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    pads_.erase(found);
  }
  Emit(GamepadConnectionEvent{id, false, {}, false});
  SDL_CloseGamepad(gamepad);
}

void SdlGamepadManager::Apply(const Change& change) {
  const auto found = pads_.find(change.id);
  if (!change.connected) {
    Remove(change.id);
  } else if (found == pads_.end()) {
    Open(change.id);
  } else if (change.remapped) {
    Describe(change.id, found->second.gamepad, true);
  }
}

void SdlGamepadManager::EmitState(SDL_JoystickID id, const Pad& pad) {
  if (!SDL_GamepadConnected(pad.gamepad)) {
    return;
  }
  for (int axis = 0; axis < SDL_GAMEPAD_AXIS_COUNT; ++axis) {
    const auto sdl_axis = static_cast<SDL_GamepadAxis>(axis);
    if (SDL_GamepadHasAxis(pad.gamepad, sdl_axis)) {
      Emit(GamepadAxisEvent{id, static_cast<std::uint8_t>(axis),
                            SDL_GetGamepadAxis(pad.gamepad, sdl_axis)});
    }
  }
  for (int button = 0; button < SDL_GAMEPAD_BUTTON_COUNT; ++button) {
    const auto sdl_button = static_cast<SDL_GamepadButton>(button);
    if (SDL_GamepadHasButton(pad.gamepad, sdl_button)) {
      Emit(GamepadButtonEvent{id, pad.letters[button],
                              SDL_GetGamepadButton(pad.gamepad, sdl_button)});
    }
  }
}

void SdlGamepadManager::ResendState() {
  if (!initialized_) {
    return;
  }
  resend_.store(true);
  SDL_SignalSemaphore(wake_);
}

bool SdlGamepadManager::HandleEvent(const PlatformEvent& event) {
  if (!initialized_) {
    return false;
  }
  if (const auto* connection =
          std::get_if<GamepadConnectionEvent>(&event.payload)) {
    if (ValidId(connection->instance_id)) {
      {
        std::lock_guard<std::mutex> lock(mutex_);
        changes_.push_back(
            {static_cast<SDL_JoystickID>(connection->instance_id),
             connection->connected, connection->remapped});
      }
      SDL_SignalSemaphore(wake_);
    }
    return true;
  }
  if (std::holds_alternative<GamepadAxisEvent>(event.payload)) {
    emit_(context_, event);
    return true;
  }
  const auto* button = std::get_if<GamepadButtonEvent>(&event.payload);
  if (button == nullptr) {
    return false;
  }
  std::uint8_t letter = 0;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto found =
        ValidId(button->instance_id)
            ? pads_.find(static_cast<SDL_JoystickID>(button->instance_id))
            : pads_.end();
    if (found == pads_.end() || button->button >= SDL_GAMEPAD_BUTTON_COUNT) {
      return true;
    }
    letter = found->second.letters[button->button];
  }
  emit_(context_,
        {event.timestamp_ns, GamepadButtonEvent{button->instance_id, letter,
                                                button->pressed}});
  return true;
}

SdlGamepadWarmup::~SdlGamepadWarmup() { Release(); }

void SdlGamepadWarmup::Start() {
  if (started_) {
    return;
  }
  started_ = true;
  held_ = SDL_InitSubSystem(SDL_INIT_GAMEPAD);
}

void SdlGamepadWarmup::Release() {
  if (!held_) {
    return;
  }
  held_ = false;
  SDL_QuitSubSystem(SDL_INIT_GAMEPAD);
}

}  // namespace platform
}  // namespace blox7
