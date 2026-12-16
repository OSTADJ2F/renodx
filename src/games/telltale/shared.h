#ifndef SRC_TELLTALE_SHARED_H_
#define SRC_TELLTALE_SHARED_H_

// Must be 32bit aligned
// Should be 4x32
// Mirrors Luma's Telltale game settings table so the layout stays stable: only append, never reorder.
// A field a title has no use for is left at the value that turns the feature off.
struct ShaderInjectData {
  float peak_white_nits;
  float diffuse_white_nits;
  float graphics_white_nits;
  float display_mode;  // 0 = SDR (sRGB), 1 = HDR10

  float title;                      // telltale::Title as a number
  float highlights_rolloff_strength;  // HDR: strength of the highlights rolloff to the display peak
  float highlights_rolloff_mode;      // HDR: 0 = max channel (keeps hue), 1 = per channel (vanilla-like whitening)
  float vanilla_hue_restore;          // 0-1 (HDR): restore the vanilla hue and chroma on highlights

  float sdr_tonemap;         // 0/1 (SDR only): soft per channel rolloff to SDR white instead of the hard clip
  float dithering;           // 0/1 (SDR only): 8 bit output dithering
  float bloom_match_vanilla;  // 0/1 (The Walking Dead)
  float bloom_hdr_range;      // 0-1 (Batman, HDR)

  float bloom_strength;        // 0-2 (Batman): 1 = vanilla
  float bloom_wide_blur;       // 0/1 (Batman)
  float emissive_boost;        // 1-4 (Batman, HDR): 1 = vanilla
  float sky_highlight_boost;   // 1-8 (Batman, HDR): 1 = vanilla

  float fx_highlight_boost;  // 1-8 (Batman, HDR): 1 = vanilla
  float sr_jitter_x;         // This frame's SR sub-pixel jitter in pixels (0 when SR is off)
  float sr_jitter_y;
  float frame_index;  // Dithering time seed

  float ui_composite;  // 0/1: the final pass blends the mod's UI texture (t1, bound by ui.hpp for frames with a UI phase)
  float reserved_0;
  float reserved_1;
  float reserved_2;
};

#ifndef __cplusplus
#if ((__SHADER_TARGET_MAJOR == 5 && __SHADER_TARGET_MINOR >= 1) || __SHADER_TARGET_MAJOR >= 6)
cbuffer shader_injection : register(b13, space50) {
#elif (__SHADER_TARGET_MAJOR < 5) || ((__SHADER_TARGET_MAJOR == 5) && (__SHADER_TARGET_MINOR < 1))
cbuffer shader_injection : register(b13) {
#endif
  ShaderInjectData shader_injection : packoffset(c0);
}

// The shaders use their own output math (luma.hlsli), the RenoDX library is only needed when a shader asks for it
#ifdef TELLTALE_USE_RENODX_LIBRARY
#include "../../shaders/renodx.hlsl"
#endif

#endif

#endif  // SRC_TELLTALE_SHARED_H_
