#ifndef SRC_GAMES_HYRULEWARRIORSAOI_SHARED_H_
#define SRC_GAMES_HYRULEWARRIORSAOI_SHARED_H_

#define RENODX_TONE_MAP_TYPE_VANILLA 0.f
#define RENODX_TONE_MAP_TYPE_PSYCHOV35 1.f

// Injected into the Lichii fragment shaders at set 1 / binding 4 (brightness patches: see tools/patch_brightness.py,
// which only read game_nits and ui_nits; the tonemap shader reads all fields). Append new fields at the end.
struct ShaderInjectData {
  float game_nits;
  float ui_nits;
  float tone_map_type;
  float peak_nits;
  float hue_strength;
  float chroma_strength;
  float hue_clip;
  float hdr_videos;
};

#ifdef __cplusplus
static_assert(sizeof(ShaderInjectData) == 8u * sizeof(float));
#else
#ifdef RENODX_HW_PROBE
// Standalone probe build: injected values hardcoded to the addon defaults.
#define RENODX_TONE_MAP_TYPE RENODX_TONE_MAP_TYPE_PSYCHOV35
#define RENODX_PEAK_NITS 1000.f
#define RENODX_GAME_NITS 203.f
#define RENODX_UI_NITS 203.f
#define RENODX_HDR_VIDEOS 1.f
#define RENODX_HUE_STRENGTH 100.f
#define RENODX_CHROMA_STRENGTH 100.f
#ifndef RENODX_HUE_CLIP
#define RENODX_HUE_CLIP 0.5f
#endif
#else
// Injected constants: space 1 / slot 4 (set 1 / binding 4). The native shader uses set 0 only.
layout(set = 1, binding = 4, scalar) uniform HyruleWarriorsShaderConstants {
  ShaderInjectData shader_injection;
} hyrulewarriors_constants;
#define shader_injection hyrulewarriors_constants.shader_injection
#define RENODX_TONE_MAP_TYPE shader_injection.tone_map_type
#define RENODX_PEAK_NITS shader_injection.peak_nits
#define RENODX_GAME_NITS shader_injection.game_nits
#define RENODX_HUE_STRENGTH shader_injection.hue_strength
#define RENODX_CHROMA_STRENGTH shader_injection.chroma_strength
#define RENODX_HUE_CLIP shader_injection.hue_clip
#define RENODX_UI_NITS shader_injection.ui_nits
#define RENODX_HDR_VIDEOS shader_injection.hdr_videos
#endif
#include "../../shaders/renodx.hlsl"
#endif

#endif  // SRC_GAMES_HYRULEWARRIORSAOI_SHARED_H_
