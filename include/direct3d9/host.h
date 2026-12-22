#ifndef BLOX7_DIRECT3D9_HOST_H_
#define BLOX7_DIRECT3D9_HOST_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "blox7/media/encoder_surface.h"

#ifdef __cplusplus
extern "C" {
#endif

#define BLOX7_D3D9_VERSION 1u

typedef void (*Blox7D3D9Text)(void* out, const char* text);

enum {
  BLOX7_D3D9_CAPTURE_BUILDING = 0,
  BLOX7_D3D9_CAPTURE_READY = 1,
  BLOX7_D3D9_CAPTURE_FAILED = 2,
};

enum {
  BLOX7_D3D9_SHOT_QUEUED = 0,
  BLOX7_D3D9_SHOT_BUSY = 1,
  BLOX7_D3D9_SHOT_FAILED = 2,
  BLOX7_D3D9_SHOT_BROKEN = 3,
};

enum {
  BLOX7_D3D9_PICTURE_LATER = 0,
  BLOX7_D3D9_PICTURE_HERE = 1,
  BLOX7_D3D9_PICTURE_LOST = 2,
};

typedef struct Blox7D3D9Area {
  int32_t left;
  int32_t top;
  int32_t width;
  int32_t height;
} Blox7D3D9Area;

typedef struct Blox7D3D9Recorder {
  const char* (*name)(void* self);
  int32_t (*build)(void* self);
  const char* (*open)(void* self, const Blox7EncoderPlanes* planes);
  bool (*size)(void* self, int32_t* width, int32_t* height);
  int32_t (*take)(void* self, int32_t slot, int32_t width, int32_t height,
                  const Blox7D3D9Area* area, const char** problem);
  int32_t (*fetch)(void* self, int32_t slot, const void** data);
  void (*done)(void* self, int32_t slot);
  void (*close)(void* self, bool alive);
} Blox7D3D9Recorder;

typedef struct Blox7D3D9Host {
  uint32_t size;
  uint32_t version;
  void* (*window)(void);
  bool (*holds_presents)(void);
  bool (*closing)(void);
  void (*before_present)(void);
  void (*after_present)(bool presented);
  int32_t (*swap_interval)(void);
  bool (*mode_changed_lately)(void);
  void (*record_failure)(const char* kind, const char* reason,
                         const char* detail);
  void (*end)(const char* kind, const char* reason, const char* detail);
  void (*log)(const char* line);
  void* (*capture_open)(const Blox7D3D9Recorder* recorder, void* self,
                        int32_t slots);
  bool (*capture_idle)(void* feed);
  void (*capture_step)(void* feed);
  void (*capture_stop)(void* feed);
  uint64_t (*memory)(void);
} Blox7D3D9Host;

typedef struct Blox7D3D9Start {
  const char* failure_path;
  uint32_t log_level;
  bool card_chosen;
  uint32_t vendor;
  uint32_t device;
} Blox7D3D9Start;

typedef struct Blox7D3D9Started {
  const char* kind;
  const char* reason;
  const char* log;
  const char* record;
  const char* card;
  const char* driver_name;
  uint32_t vendor;
  uint32_t device;
  uint32_t driver[4];
  uint32_t adapter;
  uint32_t adapter_count;
  uint32_t features;
  uint64_t video_memory;
} Blox7D3D9Started;

typedef struct Blox7D3D9Backend {
  uint32_t size;
  uint32_t version;
  const Blox7D3D9Started* (*start)(const Blox7D3D9Start* start);
  bool (*install)(uintptr_t libroblox, const char* cache_root, void* out,
                  Blox7D3D9Text error);
  bool (*merge_client_settings)(const char* json, uint32_t* pinned,
                                uint32_t* replaced, void* out,
                                Blox7D3D9Text text);
  void (*texture_memory)(uint64_t* card, uint32_t* streamed_mb);
  void (*drain_log)(void);
  void (*quit)(void);
  void (*failure_detail)(void* out, Blox7D3D9Text text);
  void (*crash_note)(char* out, size_t capacity);
  void (*trace_opengl)(uintptr_t libroblox, const char* cache_root);
} Blox7D3D9Backend;

const Blox7D3D9Backend* blox7_direct3d9_backend(const Blox7D3D9Host* host);

#ifdef __cplusplus
}
#endif

#endif
