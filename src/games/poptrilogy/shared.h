#ifndef SRC_POPTRILOGY_SHARED_H_
#define SRC_POPTRILOGY_SHARED_H_

// Must be 32bit aligned
// Should be 4x32
struct ShaderInjectData {
  float peak_white_nits;
  float diffuse_white_nits;
  float graphics_white_nits;
  float gamma_correction;
  float scene_hdr;
  // Per-frame flag set by the addon after the first post draw; the world shader then draws HUD.
  float hud;
  // 0 = Vanilla gamma-space bloom/diffusion blend, 1 = Linear. Appended last so earlier offsets stay put.
  float bloom_linear;
  // FMV movie shader (0x7E8DE71E): 0 = Bilinear, 1 = Bicubic (Catmull-Rom).
  float fmv_upscaling;
  // 0 = Off (vanilla value), 1 = On (BT.2446a inverse tone map).
  float fmv_autohdr;
  // 0 = Off, 1 = On (gradient deband plus triangular dither).
  float fmv_deband;
  // RenoDX film grain strength (0 = off), applied to the scene before the HUD.
  float film_grain;
  float random_1;
  // Strength of the game's diffusion glow (1 = vanilla).
  float diffusion;
  // Stylistic OKLab chroma boost (0 = off, 1 = max) that generates colors wider than BT.709, clamped to AP1.
  float gamut_expansion;
  // Hue/chrominance correction toward the game's clamped look (processor index, strengths 0-1).
  float hue_processor;
  float hue_correction;
  float blowout;
  // RenoDX color grading (linear BT.709 relative to paper white); defaults are an exact identity.
  float grade_exposure;
  float grade_highlights;
  float grade_shadows;
  float grade_contrast;
  float grade_saturation;
  float grade_highlight_saturation;
  float grade_flare;
  // C-Infinity rolloff compression strength (1 = default curve).
  float tone_map_shoulder_strength;
};

#ifndef __cplusplus
#ifdef __SLANG__
// Byte offset of the injection inside the push range; shaders whose pipeline already pushes data set it first.
#ifndef RENODX_SLANG_INJECTION_OFFSET
#define RENODX_SLANG_INJECTION_OFFSET 0
#endif
struct PushData {
  [[vk::offset(RENODX_SLANG_INJECTION_OFFSET)]]
  ShaderInjectData shader_injection;
};

[[vk::push_constant]]
PushData gPush;
#define shader_injection gPush.shader_injection
#else
#if ((__SHADER_TARGET_MAJOR == 5 && __SHADER_TARGET_MINOR >= 1) || __SHADER_TARGET_MAJOR >= 6)
cbuffer shader_injection : register(b13, space50) {
#elif (__SHADER_TARGET_MAJOR < 5) || ((__SHADER_TARGET_MAJOR == 5) && (__SHADER_TARGET_MINOR < 1))
cbuffer shader_injection : register(b13) {
#endif
  ShaderInjectData shader_injection : packoffset(c0);
}
#endif

#define RENODX_PEAK_WHITE_NITS             shader_injection.peak_white_nits
#define RENODX_DIFFUSE_WHITE_NITS          shader_injection.diffuse_white_nits
#define RENODX_GRAPHICS_WHITE_NITS         shader_injection.graphics_white_nits
#define RENODX_GAMMA_CORRECTION            shader_injection.gamma_correction
#define RENODX_INTERMEDIATE_ENCODING       (RENODX_GAMMA_CORRECTION + 1.f)
#define RENODX_SWAP_CHAIN_SCALING_NITS     RENODX_DIFFUSE_WHITE_NITS
#define RENODX_SWAP_CHAIN_CLAMP_NITS       RENODX_PEAK_WHITE_NITS
#define RENODX_SWAP_CHAIN_OUTPUT_PRESET    renodx::draw::SWAP_CHAIN_OUTPUT_PRESET_HDR10

#include "../../shaders/renodx.hlsl"

#endif

#endif  // SRC_POPTRILOGY_SHARED_H_
