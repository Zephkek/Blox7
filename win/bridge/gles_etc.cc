#include <GLES3/gl32.h>
#include <GLES2/gl2ext.h>

#include <cstdint>
#include <cstdlib>

#include "blox7/graphics/etc2_decoder.h"

using blox7::graphics::EtcBlockBytes;
using blox7::graphics::EtcFormat;

namespace {

constexpr size_t kStripBytes = size_t{16} << 20;
constexpr int kMaxLayers = 64;
thread_local std::uint8_t* g_buffer = nullptr;
thread_local size_t g_buffer_size = 0;

size_t strip_rows(int w, int h, int layers) {
  const size_t rows = kStripBytes / (static_cast<size_t>(w) * 4 * static_cast<size_t>(layers)) / 4 * 4;
  if (rows < 4) return 4;
  return rows < static_cast<size_t>(h) ? rows : static_cast<size_t>(h);
}

}  // namespace

extern "C" {

GLenum gles_etc_storage_format(GLenum format, int* decoder) {
  switch (format) {
    case GL_ETC1_RGB8_OES:  // etc1 is just etc2 lite
    case GL_COMPRESSED_RGB8_ETC2:
      *decoder = static_cast<int>(EtcFormat::kEtc2Rgb8);
      return GL_RGBA8;
    case GL_COMPRESSED_SRGB8_ETC2:
      *decoder = static_cast<int>(EtcFormat::kEtc2Rgb8);
      return GL_SRGB8_ALPHA8;
    case GL_COMPRESSED_RGB8_PUNCHTHROUGH_ALPHA1_ETC2:
      *decoder = static_cast<int>(EtcFormat::kEtc2Rgb8A1);
      return GL_RGBA8;
    case GL_COMPRESSED_SRGB8_PUNCHTHROUGH_ALPHA1_ETC2:
      *decoder = static_cast<int>(EtcFormat::kEtc2Rgb8A1);
      return GL_SRGB8_ALPHA8;
    case GL_COMPRESSED_RGBA8_ETC2_EAC:
      *decoder = static_cast<int>(EtcFormat::kEtc2Rgba8);
      return GL_RGBA8;
    case GL_COMPRESSED_SRGB8_ALPHA8_ETC2_EAC:
      *decoder = static_cast<int>(EtcFormat::kEtc2Rgba8);
      return GL_SRGB8_ALPHA8;
    default:
      return 0;
  }
}

int gles_etc_strip_rows(int w, int h, int layers) {
  if (w <= 0 || h <= 0 || layers <= 0 || layers > kMaxLayers) return 0;
  return static_cast<int>(strip_rows(w, h, layers));
}

int gles_etc_reserve(int w, int h, int layers) {
  if (w <= 0 || h <= 0 || layers <= 0 || layers > kMaxLayers) return 0;
  const size_t need = static_cast<size_t>(w) * strip_rows(w, h, layers) * 4 * static_cast<size_t>(layers);
  if (need <= g_buffer_size) return 1;
  std::free(g_buffer);
  g_buffer = static_cast<std::uint8_t*>(std::malloc(need));
  g_buffer_size = g_buffer ? need : 0;
  return g_buffer != nullptr;
}

void* gles_etc_decode(int decoder, const void* data, size_t size, int w, int h, int layers, int row, int rows) {
  if (!data || !gles_etc_reserve(w, h, layers) || row < 0 || row % 4 != 0 || rows <= 0 || rows > h - row ||
      static_cast<size_t>(rows) > strip_rows(w, h, layers))
    return nullptr;
  const EtcFormat format = static_cast<EtcFormat>(decoder);
  const size_t block_row_bytes = (static_cast<size_t>(w) + 3) / 4 * EtcBlockBytes(format);
  const size_t layer_source = size / static_cast<size_t>(layers);
  const size_t first = static_cast<size_t>(row) / 4 * block_row_bytes;
  const size_t source_bytes = (static_cast<size_t>(rows) + 3) / 4 * block_row_bytes;
  const size_t layer_bytes = static_cast<size_t>(w) * static_cast<size_t>(rows) * 4;
  if (first + source_bytes > layer_source) return nullptr;
  blox7::graphics::EtcDecodeJob jobs[kMaxLayers];
  for (int i = 0; i < layers; i++) {
    jobs[i].format = format;
    jobs[i].source = static_cast<const std::uint8_t*>(data) + layer_source * static_cast<size_t>(i) + first;
    jobs[i].source_bytes = source_bytes;
    jobs[i].width = static_cast<std::uint32_t>(w);
    jobs[i].height = static_cast<std::uint32_t>(rows);
    jobs[i].destination = g_buffer + layer_bytes * static_cast<size_t>(i);
    jobs[i].destination_bytes = layer_bytes;
  }
  blox7::graphics::DecodeEtcJobs(jobs, static_cast<size_t>(layers), 4);
  for (int i = 0; i < layers; i++)
    if (!jobs[i].ok) return nullptr;
  return g_buffer;
}

}  // extern "C"
