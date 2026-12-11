#include <SDL3/SDL.h>
#include <stdio.h>
#include <string.h>

enum { kBuffers = 3000, kStreams = 1500, kFrames = 64 };

struct buffer {
  Sint16 pcm[kFrames * 2];
  int released;
  const void* data;
  int size;
};

struct puller {
  int calls;
  const SDL_AudioStream* stream;
};

struct watched {
  int calls;
};

static int failures;
static Uint32 g_event_type;
static struct buffer g_buffers[kBuffers];
static struct puller g_pullers[kStreams];
static const SDL_AudioSpec kSpec = {SDL_AUDIO_S16LE, 2, 48000};

static void check(int ok, const char* what) {
  printf("%s: %s\n", ok ? "ok" : "FAILED", what);
  if (!ok) failures++;
}

static void SDLCALL buffer_done(void* userdata, const void* data, int size) {
  struct buffer* buffer = userdata;
  buffer->released++;
  buffer->data = data;
  buffer->size = size;
}

static void SDLCALL pull(void* userdata, SDL_AudioStream* stream, int additional, int total) {
  struct puller* puller = userdata;
  (void)additional;
  (void)total;
  puller->calls++;
  puller->stream = stream;
}

static bool SDLCALL watch_once(void* userdata, SDL_Event* event) {
  if (event->type == g_event_type) ((struct watched*)userdata)->calls += 1;
  return true;
}

static bool SDLCALL watch_hundred(void* userdata, SDL_Event* event) {
  if (event->type == g_event_type) ((struct watched*)userdata)->calls += 100;
  return true;
}

static bool SDLCALL watch_2(void* userdata, SDL_Event* event) { return userdata || event; }
static bool SDLCALL watch_3(void* userdata, SDL_Event* event) { return userdata || event; }
static bool SDLCALL watch_4(void* userdata, SDL_Event* event) { return userdata || event; }
static bool SDLCALL watch_5(void* userdata, SDL_Event* event) { return userdata || event; }

static void push_event(void) {
  SDL_Event event;
  memset(&event, 0, sizeof event);
  event.type = g_event_type;
  SDL_PushEvent(&event);
  SDL_FlushEvent(g_event_type);
}

static void every_buffer_comes_back(void) {
  SDL_AudioStream* stream = SDL_CreateAudioStream(&kSpec, &kSpec);
  Sint16 out[kFrames * 2 * 4];
  int queued = 0;
  for (int i = 0; i < kBuffers; i++) {
    queued += SDL_PutAudioStreamDataNoCopy(stream, g_buffers[i].pcm, (int)sizeof g_buffers[i].pcm, buffer_done,
                                           &g_buffers[i]);
    if (i % 4 == 3) SDL_GetAudioStreamData(stream, out, (int)sizeof out);
  }
  SDL_DestroyAudioStream(stream);
  int right = 0;
  for (int i = 0; i < kBuffers; i++)
    right += g_buffers[i].released == 1 && g_buffers[i].data == g_buffers[i].pcm &&
             g_buffers[i].size == (int)sizeof g_buffers[i].pcm;
  printf("%d of %d buffers queued, %d released once with their own pointer and size\n", queued, kBuffers, right);
  check(queued == kBuffers && right == kBuffers, "each borrowed buffer comes back to its own user pointer");
}

static void every_stream_reaches_its_puller(void) {
  int right = 0;
  for (int i = 0; i < kStreams; i++) {
    SDL_AudioStream* stream = SDL_CreateAudioStream(&kSpec, &kSpec);
    Sint16 out[kFrames * 2];
    if (stream && SDL_SetAudioStreamGetCallback(stream, pull, &g_pullers[i]))
      SDL_GetAudioStreamData(stream, out, (int)sizeof out);
    right += g_pullers[i].calls == 1 && g_pullers[i].stream == stream;
    SDL_DestroyAudioStream(stream);
  }
  printf("%d of %d short-lived streams called their own puller\n", right, kStreams);
  check(right == kStreams, "each stream's get callback gets that stream's user pointer");
}

static void watches_keep_their_identity(void) {
  struct watched first = {0}, second = {0};
  SDL_AddEventWatch(watch_once, &first);
  SDL_AddEventWatch(watch_once, &second);
  SDL_AddEventWatch(watch_hundred, &first);
  push_event();
  check(first.calls == 101 && second.calls == 1, "one function under two user pointers is called for each");
  SDL_RemoveEventWatch(watch_once, &first);
  push_event();
  check(first.calls == 201 && second.calls == 2, "removing one pair leaves the same function's other pair");
  SDL_RemoveEventWatch(watch_once, &second);
  SDL_RemoveEventWatch(watch_hundred, &first);
  push_event();
  check(first.calls == 201 && second.calls == 2, "removed watches stay quiet");
}

static int run_out_of_trampolines(void) {
  bool (SDLCALL *const watches[])(void*, SDL_Event*) = {watch_once, watch_hundred, watch_2, watch_3, watch_4, watch_5};
  for (size_t i = 0; i < sizeof watches / sizeof watches[0]; i++) {
    SDL_AddEventWatch(watches[i], NULL);
    printf("added event watch function %zu\n", i + 1);
  }
  printf("FAILED: more event watch functions than trampolines and no fatal error\n");
  return 1;
}

int main(int argc, char** argv) {
  setvbuf(stdout, NULL, _IONBF, 0);
  if (!SDL_Init(SDL_INIT_EVENTS)) {
    printf("SDL_Init failed: %s\n", SDL_GetError());
    return 2;
  }
  g_event_type = SDL_RegisterEvents(1);
  if (argc > 1 && strcmp(argv[1], "overflow") == 0) return run_out_of_trampolines();
  every_buffer_comes_back();
  every_stream_reaches_its_puller();
  watches_keep_their_identity();
  SDL_Quit();
  printf("%s\n", failures ? "FAILED" : "all passed");
  return failures ? 1 : 0;
}
