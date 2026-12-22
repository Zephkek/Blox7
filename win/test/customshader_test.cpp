#include <windows.h>

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>

#include "../../include/direct3d9/effect_file.h"
#include "../blox7/blox7.h"

extern "C" {
__declspec(dllexport) DWORD NvOptimusEnablement = 0;
__declspec(dllexport) int AmdPowerXpressRequestHighPerformance = 0;
}

namespace {

namespace fs = std::filesystem;

int g_failures = 0;

void expect(bool ok, const std::string& what) {
  std::printf("%s  %s\n", ok ? "ok  " : "FAIL", what.c_str());
  std::fflush(stdout);
  if (!ok) ++g_failures;
}

std::string read_file(const fs::path& path) {
  std::ifstream in(path, std::ios::binary);
  std::stringstream all;
  all << in.rdbuf();
  return all.str();
}

void write_file(const fs::path& path, const std::string& text) {
  fs::create_directories(path.parent_path());
  std::ofstream(path, std::ios::binary) << text;
}

std::string env(const wchar_t* name) {
  wchar_t value[1024] = L"";
  GetEnvironmentVariableW(name, value, 1024);
  return blox7::narrow(value);
}

const std::string kHead =
    "#version 450\nlayout(location = 0) in vec2 uv;\nlayout(location = 0) out vec4 color;\n"
    "layout(binding = 0) uniform sampler2D source;\n";

std::string shader(const std::string& body) { return kHead + "void main() {\n" + body + "\n}\n"; }

struct Bench {
  blox7::Paths paths;
  fs::path home;

  explicit Bench(const fs::path& runtime) {
    wchar_t temp[MAX_PATH];
    GetTempPathW(MAX_PATH, temp);
    home = fs::path(temp) / (L"blox7 shaders " + std::to_wstring(GetCurrentProcessId()));
    fs::remove_all(home);
    fs::create_directories(home);
    paths.home = home.wstring();
    paths.data = (home / L"data").wstring();
    paths.runtime = runtime.wstring();
  }
  ~Bench() {
    std::error_code ignored;
    fs::remove_all(home, ignored);
  }

  std::wstring file(const wchar_t* name, const std::string& text, int hours_old = 0) const {
    const fs::path path = home / L"mine" / name;
    write_file(path, text);
    fs::last_write_time(path, fs::file_time_type::clock::now() - std::chrono::hours(hours_old));
    return path.wstring();
  }

  std::string made(bool direct3d9) const { return read_file(home / (direct3d9 ? L"shader.b9fx" : L"shader.spv")); }

  bool usable(bool direct3d9) const {
    const std::string bytes = made(direct3d9);
    const std::uint32_t head[] = {B9FX_MAGIC, B9FX_VERSION};
    return bytes.size() > 20 && (direct3d9 ? std::memcmp(bytes.data(), head, sizeof head) == 0
                                           : bytes.compare(0, 4, "\x03\x02\x23\x07") == 0);
  }

  std::string build(const std::wstring& source, bool direct3d9) const {
    return blox7::narrow(blox7::compile_shader(paths, source, direct3d9));
  }

  std::string refresh(const std::wstring& source, bool direct3d9, bool* rebuilt) const {
    return blox7::narrow(blox7::refresh_shader(paths, source, direct3d9, rebuilt));
  }
};

const char* name(bool direct3d9) { return direct3d9 ? "Direct3D 9: " : "Vulkan: "; }

void messages(const Bench& bench) {
  for (const bool direct3d9 : {false, true}) {
    const std::string on = name(direct3d9);
    std::string said = bench.build(bench.paths.runtime + L"\\share\\blox7\\shaders\\vignette-scanlines.frag", direct3d9);
    expect(said.empty() && bench.usable(direct3d9), on + "the example that comes with Blox7 is built " + said);
    said = bench.build(bench.file(L"a.frag", shader("  vec3 c = texture(source, uv).rgb;\n  color = vec4(c * brightnes, 1.0);")), direct3d9);
    expect(said == "line 7: error: 'brightnes' : undeclared identifier", on + "a mistake is named with its line: " + said);
    said = bench.build(bench.file(L"a.frag", kHead), direct3d9);
    expect(said.find("Missing entry point") != std::string::npos, on + "no main(): " + said);
    said = bench.build(bench.file(L"a.frag", "void main() {}\n"), direct3d9);
    expect(said.find("version 140 or higher") != std::string::npos, on + "no #version line: " + said);
    write_file(bench.home / L"mine" / L"part.glsl", "vec3 half_of(vec3 c) { return c * 0.5; }\n");
    std::string text = shader("  color = vec4(half_of(texture(source, uv).rgb), 1.0);");
    text.insert(text.find('\n') + 1, "#include \"part.glsl\"\n");
    said = bench.build(bench.file(L"a.frag", text), direct3d9);
    expect(said.empty(), on + "a file next to it can be included " + said);
    said = bench.build(bench.home.wstring() + L"\\mine\\nothing.frag", direct3d9);
    expect(said == "The shader file is gone.", on + "a missing file: " + said);
    blox7::Paths empty = bench.paths;
    empty.runtime = bench.paths.home;
    said = blox7::narrow(blox7::compile_shader(empty, bench.file(L"a.frag", shader("  color = vec4(1.0);")), direct3d9));
    expect(said == (direct3d9 ? "b7shaders.exe" : "glslc.exe") + std::string(" is missing from the Blox7 runtime."),
           on + "a missing compiler: " + said);
  }
  const std::wstring foreign = bench.file(L"\x043c\x043e\x0439 \x65e5\x672c.frag", shader("  color = texture(source, uv);"));
  expect(bench.build(foreign, true).empty() && bench.usable(true), "Direct3D 9: a file name in any language");
  std::string reads = "  color = texture(source, uv);\n", chain = reads;
  for (int i = 1; i <= 300; i++) {
    const std::string n = std::to_string(i);
    reads += "  color += texture(source, uv * 1." + n + " + color.xy) * " + n + ".5;\n";
    chain += "  color += texture(source, color.xy * 1." + n + ") * " + n + ".5;\n";
  }
  const struct {
    const char* what;
    std::string body;
    const char* message;
  } beyond[] = {
      {"bits", "  uint n = uint(gl_FragCoord.x);\n  n ^= n >> 3;\n  color = vec4(float(n & 1u));",
       "error: integer math that shader model 3 can't do exactly: an xor"},
      {"a second picture", "  color = texture(source, uv) * texture(noise, uv);",
       "error: Blox7 has nothing to put into noise"},
      {"300 reads in a row", chain, " instructions, Direct3D 9 runs up to 512"},
      {"300 places at once", reads, "error: it needs more registers than Direct3D 9 has"},
  };
  for (const auto& row : beyond) {
    std::string text = shader(row.body);
    if (text.find("noise") != std::string::npos) text.insert(kHead.size(), "layout(binding = 1) uniform sampler2D noise;\n");
    const std::wstring file = bench.file(L"b.frag", text);
    expect(bench.build(file, false).empty(), std::string("Vulkan's compiler takes ") + row.what);
    const std::string said = bench.build(file, true);
    expect(said.find(row.message) != std::string::npos, std::string("Direct3D 9 says why it can't do ") + row.what + ": " + said);
  }
}

void builds(const Bench& bench) {
  bool rebuilt = false;
  for (const bool direct3d9 : {false, true}) {
    const std::string on = name(direct3d9);
    const std::wstring red = bench.file(L"red.frag", shader("  color = vec4(1.0, 0.0, 0.0, 1.0);"), 5);
    const std::wstring dark = bench.file(L"dark.frag", shader("  color = texture(source, uv) * 0.5;"), 7);
    const std::wstring broken = bench.file(L"broken.frag", shader("  colour = 1;"), 9);
    expect(bench.refresh(red, direct3d9, &rebuilt).empty() && rebuilt, on + "the first start builds the shader");
    const std::string first = bench.made(direct3d9);
    expect(bench.refresh(red, direct3d9, &rebuilt).empty() && !rebuilt, on + "the next one uses it as it is");
    bench.file(L"red.frag", shader("  color = vec4(0.5, 0.0, 0.0, 1.0);"));
    expect(bench.refresh(red, direct3d9, &rebuilt).empty() && rebuilt && bench.made(direct3d9) != first,
           on + "a changed file is built again");
    const std::string second = bench.made(direct3d9);
    bench.file(L"red.frag", shader("  color = vec4(0.25, 0.0, 0.0, 1.0);"), 48);
    expect(bench.refresh(red, direct3d9, &rebuilt).empty() && rebuilt && bench.made(direct3d9) != second,
           on + "an older file put in its place is built too");
    expect(bench.build(dark, direct3d9).empty(), on + "another shader is picked");
    const std::string other = bench.made(direct3d9);
    expect(bench.refresh(red, direct3d9, &rebuilt).empty() && rebuilt && bench.made(direct3d9) != other,
           on + "the pick was cancelled: the saved shader is built again");
    expect(!bench.build(broken, direct3d9).empty() && !bench.refresh(broken, direct3d9, &rebuilt).empty() && !rebuilt,
           on + "a broken shader doesn't pass off the last one as its own");
    expect(bench.refresh(red, !direct3d9, &rebuilt).empty() && rebuilt && bench.usable(!direct3d9),
           on + "after a change of the renderer it is built for the other one");
    expect(bench.refresh(red, direct3d9, &rebuilt).empty() && rebuilt, on + "and back");
  }
}

void starts(const Bench& bench) {
  const std::wstring file = bench.file(L"red.frag", shader("  color = vec4(1.0, 0.0, 0.0, 1.0);"), 5);
  const std::string sliders = "sharpen=0.40,vibrance=0.35,contrast=1.08,brightness=0.00,fxaa=1";
  for (const bool direct3d9 : {false, true}) {
    const std::string on = name(direct3d9), ends = direct3d9 ? "/shader.b9fx" : "/shader.spv";
    write_file(fs::path(bench.paths.home) / L"launcher.ini", "effects=vivid\nfx_fxaa=1\nshader=" + blox7::narrow(file) + "\n");
    write_file(fs::path(bench.paths.data) / L"root\\.config\\blox7\\config.yaml", std::string("graphics:\n  backend: ") + (direct3d9 ? "direct3d9" : "direct-vulkan") + "\n");
    SetEnvironmentVariableW(L"BLOX7_GRAPHICS_BACKEND", nullptr);
    blox7::apply_launch_settings(bench.paths, true);
    const std::string fx = env(L"BLOX7_POST_FX"), compiled = env(L"BLOX7_POST_SHADER");
    expect(fx == sliders, on + "the runtime gets the effects: " + fx);
    expect(compiled.size() > ends.size() && compiled.compare(compiled.size() - ends.size(), ends.size(), ends) == 0 && bench.usable(direct3d9),
           on + "and the custom shader, built for it");
  }
}

}  // namespace

int wmain(int argc, wchar_t** argv) {
  if (argc != 2) {
    std::printf("usage: customshader_test <runtime folder>\n");
    return 2;
  }
  const Bench bench{fs::path(argv[1])};
  messages(bench);
  builds(bench);
  starts(bench);
  std::printf("%d failed\n", g_failures);
  return g_failures ? 1 : 0;
}
