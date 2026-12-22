#include <cstdio>
#include <string>

#include "runtime/renderer_start_watch.h"

namespace {

int g_failures = 0;

void Expect(bool ok, const std::string& what) {
  std::printf("%s  %s\n", ok ? "ok  " : "FAIL", what.c_str());
  if (!ok) ++g_failures;
}

std::string Line(const std::string& text) {
  return "2026-12-12T22:22:30.633Z,0.633521,5a78bcc0,6,Error [FLog::SurfaceController] " + text;
}

std::string Run(bool vulkan, std::initializer_list<const char*> lines) {
  blox7::runtime::RendererStartWatch watch;
  std::string said;
  for (const char* line : lines) {
    const std::string now = watch.Observe(Line(line), vulkan);
    if (!now.empty() && said.empty()) said = now;
  }
  return said;
}

std::string Direct3D9(std::initializer_list<const char*> lines) {
  blox7::runtime::RendererStartWatch watch;
  for (const char* line : lines) {
    const std::string now = watch.ObserveDirect3D9(Line(line));
    if (!now.empty()) return now;
  }
  return {};
}

std::string Said(const char* reason) {
  return std::string("Roblox couldn't start its graphics: ") + reason +
         ". Pick another renderer in Settings. If you added fast flags, press Reset all on the Flags tab.";
}

}  // namespace

int main() {
  Expect(Run(false, {"[_:1]::replaceDataModel: (stage:0, window = 0x405ea) [tid:0x5a78bcc0]", "Mode 6 failed: Unable to load Vulkan API",
                     "Mode 6 failed: Unable to load Vulkan API", "Mode 4 failed: OpenGL is disabled", "RenderView is NULL"}) ==
             Said("OpenGL is disabled"),
         "opengl switched off by a flag");
  Expect(Run(true, {"Mode 6 failed: Unable to pick Vulkan device", "Mode 4 failed: Error creating context: eglGetDisplay 3001",
                    "RenderView is NULL"}) == Said("Unable to pick Vulkan device"),
         "no vulkan device roblox accepts");
  Expect(Run(false, {"Mode 6 failed: Unable to load Vulkan API",
                     "Mode 4 failed: OpenGL ES 3.0 support or higher required on mobile hardware.", "RenderView is NULL"}) ==
             Said("OpenGL ES 3.0 support or higher required on mobile hardware"),
         "a driver without opengl es 3");
  Expect(Run(true, {"Mode 6 failed: Unable to create Vulkan device"}).empty(), "one failed try is not the end");
  Expect(Run(true, {"Mode 6 failed: Unable to create Vulkan device", "SurfaceController[_:1]::start dataModel(0x22d9bc58)"}).empty(),
         "a renderer that works after a failed try goes on");
  Expect(Run(false, {"RenderView is NULL"}).empty(), "no renderer without a reason, as when roblox closes, is left alone");
  blox7::runtime::RendererStartWatch watch;
  watch.Observe("[FLog::Output] Mode 4 failed: OpenGL is disabled", false);
  Expect(watch.Observe("[FLog::Output] RenderView is NULL", false).empty() && watch.Observe(Line("RenderView is NULL"), false).empty(),
         "the same words from a game's script don't count");
  Expect(Direct3D9({"[_:1]::replaceDataModel: (stage:0, window = 0x405ea) [tid:0x5a78bcc0]",
                    "Mode 2 failed: Direct3D 9 refused: the graphics card lacks shader model 3.0."}) ==
             "Direct3D 9 refused: the graphics card lacks shader model 3.0",
         "direct3d9 ends on mode 2 failed with its reason");
  Expect(Direct3D9({"Mode 2 failed: "}) == "the device couldn't be created", "mode 2 failed without a reason");
  Expect(Direct3D9({"Mode 6 failed: Unable to load Vulkan API", "Mode 4 failed: OpenGL is disabled"}).empty(),
         "other modes failing is not the end in direct3d9 mode");
  Expect(Direct3D9({"Mode 6 failed: Unable to load Vulkan API", "Mode 4 failed: Error creating context",
                    "RenderView is NULL"}) == "Roblox never asked for Direct3D 9 (Error creating context)",
         "no renderer at all without a mode 2 try names the last reason");
  Expect(Direct3D9({"RenderView is NULL"}) == "Roblox never asked for Direct3D 9", "no renderer and no reason");
  Expect(Direct3D9({"SurfaceController[_:1]::start dataModel(0x22d9bc58)", "Mode 12 failed: x"}).empty(),
         "a started renderer and other lines are left alone");
  blox7::runtime::RendererStartWatch d3d9_watch;
  Expect(d3d9_watch.ObserveDirect3D9("[FLog::Output] Mode 2 failed: from a script").empty() &&
             d3d9_watch.ObserveDirect3D9("Mode 2 failed: no tag").empty(),
         "mode 2 words outside the SurfaceController tag don't count");
  std::printf("%s\n", g_failures == 0 ? "ok" : "FAILED");
  return g_failures == 0 ? 0 : 1;
}
