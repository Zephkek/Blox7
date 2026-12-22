#ifndef BLOX7_DIRECT3D9_CARD_CAPS_H_
#define BLOX7_DIRECT3D9_CARD_CAPS_H_

#include <stdint.h>

#define B9_FEATURE_HAL_HWVP 0x00000001u
#define B9_FEATURE_SM3 0x00000002u
#define B9_FEATURE_VTF_A32F 0x00000004u
#define B9_FEATURE_DECL_TYPES 0x00000008u
#define B9_FEATURE_INDEX32 0x00000010u
#define B9_FEATURE_NPOT 0x00000020u
#define B9_FEATURE_SEPARATE_ALPHA 0x00000080u
#define B9_FEATURE_INSTANCING 0x00000100u
#define B9_FEATURE_STREAM_OFFSET 0x00000200u
#define B9_FEATURE_REQUIRED                                                                                    \
  (B9_FEATURE_HAL_HWVP | B9_FEATURE_SM3 | B9_FEATURE_VTF_A32F | B9_FEATURE_DECL_TYPES | B9_FEATURE_INDEX32 | \
   B9_FEATURE_NPOT | B9_FEATURE_SEPARATE_ALPHA | B9_FEATURE_INSTANCING | B9_FEATURE_STREAM_OFFSET)

#ifdef __cplusplus
namespace b9 {

struct RequiredFeature {
  uint32_t bit;
  const char* name;
};

inline constexpr RequiredFeature kRequiredFeatures[] = {
    {B9_FEATURE_HAL_HWVP, "a hardware device with hardware vertex processing"},
    {B9_FEATURE_SM3, "shader model 3.0"},
    {B9_FEATURE_VTF_A32F, "vertex texture fetch from 32-bit float textures"},
    {B9_FEATURE_DECL_TYPES, "the vertex formats the game uses (UBYTE4, SHORT2N, SHORT4N, FLOAT16)"},
    {B9_FEATURE_INDEX32, "32-bit indices"},
    {B9_FEATURE_NPOT, "textures of any size (non power of two)"},
    {B9_FEATURE_SEPARATE_ALPHA, "separate alpha blending"},
    {B9_FEATURE_INSTANCING, "instancing"},
    {B9_FEATURE_STREAM_OFFSET, "vertex stream offsets"},
};

constexpr uint32_t RequiredBits() {
  uint32_t bits = 0;
  for (const RequiredFeature& feature : kRequiredFeatures) bits |= feature.bit;
  return bits;
}
static_assert(RequiredBits() == B9_FEATURE_REQUIRED, "B9_FEATURE_REQUIRED");

constexpr const RequiredFeature* FirstMissing(uint32_t features) {
  for (const RequiredFeature& feature : kRequiredFeatures)
    if (!(features & feature.bit)) return &feature;
  return nullptr;
}

#ifdef DIRECT3D_VERSION
inline uint32_t RequiredByCaps(IDirect3D9* d3d, UINT adapter, D3DFORMAT display, const D3DCAPS9& caps) {
  uint32_t features = 0;
  if (caps.DevCaps & D3DDEVCAPS_HWTRANSFORMANDLIGHT) features |= B9_FEATURE_HAL_HWVP;
  if ((caps.VertexShaderVersion & 0xFFFF) >= 0x300 && (caps.PixelShaderVersion & 0xFFFF) >= 0x300)
    features |= B9_FEATURE_SM3 | B9_FEATURE_INSTANCING;
  if (SUCCEEDED(d3d->CheckDeviceFormat(adapter, D3DDEVTYPE_HAL, display, D3DUSAGE_QUERY_VERTEXTEXTURE, D3DRTYPE_TEXTURE,
                                       D3DFMT_A32B32G32R32F)))
    features |= B9_FEATURE_VTF_A32F;
  const DWORD decl = D3DDTCAPS_UBYTE4 | D3DDTCAPS_UBYTE4N | D3DDTCAPS_SHORT2N | D3DDTCAPS_SHORT4N | D3DDTCAPS_FLOAT16_2 |
                     D3DDTCAPS_FLOAT16_4;
  if ((caps.DeclTypes & decl) == decl) features |= B9_FEATURE_DECL_TYPES;
  if (caps.MaxVertexIndex > 0xFFFF) features |= B9_FEATURE_INDEX32;
  if (!(caps.TextureCaps & D3DPTEXTURECAPS_POW2) || (caps.TextureCaps & D3DPTEXTURECAPS_NONPOW2CONDITIONAL))
    features |= B9_FEATURE_NPOT;
  if (caps.PrimitiveMiscCaps & D3DPMISCCAPS_SEPARATEALPHABLEND) features |= B9_FEATURE_SEPARATE_ALPHA;
  if (caps.DevCaps2 & D3DDEVCAPS2_STREAMOFFSET) features |= B9_FEATURE_STREAM_OFFSET;
  return features;
}
#endif

}  // namespace b9
#endif

#endif
