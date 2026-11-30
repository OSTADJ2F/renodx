#ifndef SRC_GAMES_SUPERMARIOBROSWONDER_SHARED_H_
#define SRC_GAMES_SUPERMARIOBROSWONDER_SHARED_H_

#define RENODX_TONE_MAP_TYPE_VANILLA 0.f
#define RENODX_TONE_MAP_TYPE_PSYCHOV35 1.f

// Injected into the Lichii fragment shaders at set 1 / binding 4. Append new fields at the end.
struct ShaderInjectData {
  float tone_map_type;
  float game_nits;
  float ui_nits;
  float peak_nits;
  float hue_strength;
  float chroma_strength;
  float hue_clip;
  float gamma_correction;  // 0 = off (piecewise sRGB), 1 = 2.2, 2 = 2.4
  // Colour grading (PsychoV35 only, applied to the scene before the tonemap; 1 = neutral)
  float tone_map_exposure;
  float tone_map_highlights;
  float tone_map_shadows;
  float tone_map_contrast;
  float tone_map_saturation;
};

#ifdef __cplusplus
static_assert(sizeof(ShaderInjectData) == 13u * sizeof(float));
#else
#ifdef RENODX_WONDER_PROBE
// Standalone probe build: injected values hardcoded to the planned addon defaults.
#define RENODX_TONE_MAP_TYPE RENODX_TONE_MAP_TYPE_PSYCHOV35
#define RENODX_PEAK_NITS 1000.f
#define RENODX_GAME_NITS 203.f
#define RENODX_UI_NITS 203.f
#define RENODX_GAMMA_CORRECTION 0.f
#define RENODX_TONE_MAP_EXPOSURE 1.f
#define RENODX_TONE_MAP_HIGHLIGHTS 1.f
#define RENODX_TONE_MAP_SHADOWS 1.f
#define RENODX_TONE_MAP_CONTRAST 1.f
#define RENODX_TONE_MAP_SATURATION 1.f
#define RENODX_HUE_STRENGTH 100.f
#define RENODX_CHROMA_STRENGTH 100.f
#ifndef RENODX_HUE_CLIP
#define RENODX_HUE_CLIP 0.5f
#endif
#else
// Injected constants: space 1 / slot 4 (set 1 / binding 4). The native shader uses set 0 only.
layout(set = 1, binding = 4, scalar) uniform WonderShaderConstants {
  ShaderInjectData shader_injection;
} wonder_constants;
#define shader_injection wonder_constants.shader_injection
#define RENODX_TONE_MAP_TYPE shader_injection.tone_map_type
#define RENODX_PEAK_NITS shader_injection.peak_nits
#define RENODX_GAME_NITS shader_injection.game_nits
#define RENODX_UI_NITS shader_injection.ui_nits
#define RENODX_HUE_STRENGTH shader_injection.hue_strength
#define RENODX_CHROMA_STRENGTH shader_injection.chroma_strength
#define RENODX_HUE_CLIP shader_injection.hue_clip
#define RENODX_GAMMA_CORRECTION shader_injection.gamma_correction
#define RENODX_TONE_MAP_EXPOSURE shader_injection.tone_map_exposure
#define RENODX_TONE_MAP_HIGHLIGHTS shader_injection.tone_map_highlights
#define RENODX_TONE_MAP_SHADOWS shader_injection.tone_map_shadows
#define RENODX_TONE_MAP_CONTRAST shader_injection.tone_map_contrast
#define RENODX_TONE_MAP_SATURATION shader_injection.tone_map_saturation
#endif
#include "../../shaders/renodx.hlsl"
#endif

#endif  // SRC_GAMES_SUPERMARIOBROSWONDER_SHARED_H_
