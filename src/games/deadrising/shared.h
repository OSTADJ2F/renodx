#ifndef SRC_GAMES_DEADRISING_SHARED_H_
#define SRC_GAMES_DEADRISING_SHARED_H_

// #define RENODX_PEAK_WHITE_NITS                 1000.f
// #define RENODX_DIFFUSE_WHITE_NITS              renodx::color::bt2408::REFERENCE_WHITE
// #define RENODX_GRAPHICS_WHITE_NITS             renodx::color::bt2408::GRAPHICS_WHITE
// #define RENODX_COLOR_GRADE_STRENGTH            1.f
// #define RENODX_TONE_MAP_TYPE                   5.f
// // // // // // // // // #define RENODX_TONE_MAP_HUE_CORRECTION         1.f
// #define RENODX_TONE_MAP_HUE_SHIFT              0
// #define RENODX_TONE_MAP_WORKING_COLOR_SPACE    color::convert::COLOR_SPACE_BT709
// #define RENODX_TONE_MAP_CLAMP_COLOR_SPACE      color::convert::COLOR_SPACE_NONE
// #define RENODX_TONE_MAP_CLAMP_PEAK             color::convert::COLOR_SPACE_BT709
// #define RENODX_TONE_MAP_HUE_PROCESSOR          HUE_PROCESSOR_OKLAB
// #define RENODX_TONE_MAP_PER_CHANNEL            0
// #define RENODX_GAMMA_CORRECTION                GAMMA_CORRECTION_GAMMA_2_2
// #define RENODX_INTERMEDIATE_SCALING            (RENODX_DIFFUSE_WHITE_NITS / RENODX_GRAPHICS_WHITE_NITS)
// #define RENODX_INTERMEDIATE_ENCODING           (RENODX_GAMMA_CORRECTION + 1.f)
// #define RENODX_INTERMEDIATE_COLOR_SPACE        color::convert::COLOR_SPACE_BT709
// #define RENODX_SWAP_CHAIN_DECODING             RENODX_INTERMEDIATE_ENCODING
// #define RENODX_SWAP_CHAIN_DECODING_COLOR_SPACE RENODX_INTERMEDIATE_COLOR_SPACE
// #define RENODX_SWAP_CHAIN_CUSTOM_COLOR_SPACE   COLOR_SPACE_CUSTOM_BT709D65
// #define RENODX_SWAP_CHAIN_SCALING_NITS         RENODX_GRAPHICS_WHITE_NITS
// #define RENODX_SWAP_CHAIN_CLAMP_NITS           RENODX_PEAK_WHITE_NITS
// #define RENODX_SWAP_CHAIN_CLAMP_COLOR_SPACE    color::convert::COLOR_SPACE_UNKNOWN
// #define RENODX_SWAP_CHAIN_ENCODING             ENCODING_SCRGB
// #define RENODX_SWAP_CHAIN_ENCODING_COLOR_SPACE color::convert::COLOR_SPACE_BT709

// Must be 32bit aligned
// Should be 4x32
struct ShaderInjectData {
  float peak_white_nits;
  float diffuse_white_nits;
  float graphics_white_nits;
  float color_grade_strength;
  float tone_map_type;
  float prism_exposure;
  float prism_saturation;
  float prism_highlight_saturation;
  float prism_blowout;
  float prism_highlight_intensity;
  float prism_highlight_definition;
  float prism_contrast;
  float prism_shadow_softness;
  float prism_shadow_brightness;
  float prism_deep_shadow;
  float prism_anchor_in;
  float prism_anchor_out;
  float prism_shoulder;
  float prism_compression;
  float prism_white_clip;
  float prism_contrast_mode;
  float tone_map_hue_correction;
  float tone_map_hue_shift;
  float tone_map_working_color_space;
  float tone_map_clamp_color_space;
  float tone_map_clamp_peak;
  float tone_map_hue_processor;
  float tone_map_per_channel;
  float gamma_correction;
  float intermediate_scaling;
  float intermediate_encoding;
  float intermediate_color_space;
  float swap_chain_decoding;
  float swap_chain_gamma_correction;
  //  float swap_chain_decoding_color_space;
  float swap_chain_custom_color_space;
  // float swap_chain_scaling_nits;
  // float swap_chain_clamp_nits;
  float swap_chain_clamp_color_space;
  float swap_chain_encoding;
  float swap_chain_encoding_color_space;
  float custom_flip_uv_y;
  float custom_gamma_mode;
  float custom_fxaa_mode;
  float custom_shadow_quality;
  float custom_alpha_coverage;
  float custom_bloom_type;
  float custom_bloom_strength;
  float custom_bloom_fft_active;
  float custom_bloom_rect_x;
  float custom_bloom_rect_y;
  float custom_bloom_rect_width;
  float custom_bloom_rect_height;
  float custom_fxaa_skip;
  float custom_motion_blur_active;  // 1 while the mod motion blur runs: 0xE9297461 (game motion blur) passes the scene through
};

#ifndef __cplusplus
#if ((__SHADER_TARGET_MAJOR == 5 && __SHADER_TARGET_MINOR >= 1) || __SHADER_TARGET_MAJOR >= 6)
cbuffer shader_injection : register(b13, space50) {
#elif (__SHADER_TARGET_MAJOR < 5) || ((__SHADER_TARGET_MAJOR == 5) && (__SHADER_TARGET_MINOR < 1))
cbuffer shader_injection : register(b13) {
#endif
  ShaderInjectData shader_injection : packoffset(c0);
}

#define RENODX_TONE_MAP_TYPE                 shader_injection.tone_map_type
#define RENODX_PEAK_WHITE_NITS               shader_injection.peak_white_nits
#define RENODX_DIFFUSE_WHITE_NITS            shader_injection.diffuse_white_nits
#define RENODX_GRAPHICS_WHITE_NITS           shader_injection.graphics_white_nits
#define RENODX_GAMMA_CORRECTION              shader_injection.gamma_correction
#define RENODX_TONE_MAP_PER_CHANNEL          shader_injection.tone_map_per_channel
#define RENODX_TONE_MAP_WORKING_COLOR_SPACE  shader_injection.tone_map_working_color_space
#define RENODX_TONE_MAP_HUE_PROCESSOR        shader_injection.tone_map_hue_processor
#define RENODX_TONE_MAP_HUE_CORRECTION       shader_injection.tone_map_hue_correction
#define RENODX_TONE_MAP_HUE_SHIFT            shader_injection.tone_map_hue_shift
#define RENODX_TONE_MAP_CLAMP_COLOR_SPACE    shader_injection.tone_map_clamp_color_space
#define RENODX_TONE_MAP_CLAMP_PEAK           shader_injection.tone_map_clamp_peak
#define RENODX_COLOR_GRADE_STRENGTH          shader_injection.color_grade_strength
#define RENODX_INTERMEDIATE_ENCODING         shader_injection.intermediate_encoding
#define RENODX_SWAP_CHAIN_DECODING           shader_injection.swap_chain_decoding
#define RENODX_SWAP_CHAIN_GAMMA_CORRECTION   shader_injection.swap_chain_gamma_correction
// #define RENODX_SWAP_CHAIN_DECODING_COLOR_SPACE shader_injection.swap_chain_decoding_color_space
#define RENODX_SWAP_CHAIN_CUSTOM_COLOR_SPACE shader_injection.swap_chain_custom_color_space
// #define RENODX_SWAP_CHAIN_SCALING_NITS         shader_injection.swap_chain_scaling_nits
// #define RENODX_SWAP_CHAIN_CLAMP_NITS           shader_injection.swap_chain_clamp_nits
#define RENODX_SWAP_CHAIN_CLAMP_COLOR_SPACE    shader_injection.swap_chain_clamp_color_space
#define RENODX_SWAP_CHAIN_ENCODING             shader_injection.swap_chain_encoding
#define RENODX_SWAP_CHAIN_ENCODING_COLOR_SPACE shader_injection.swap_chain_encoding_color_space
#define CUSTOM_GAMMA_MODE                     shader_injection.custom_gamma_mode
#define CUSTOM_FXAA_MODE                       shader_injection.custom_fxaa_mode
#define CUSTOM_FXAA_SKIP                       shader_injection.custom_fxaa_skip
#define CUSTOM_MOTION_BLUR_ACTIVE              shader_injection.custom_motion_blur_active
#define CUSTOM_SHADOW_QUALITY                  shader_injection.custom_shadow_quality
#define CUSTOM_ALPHA_COVERAGE                  shader_injection.custom_alpha_coverage

#include "../../shaders/renodx.hlsl"

// DOF downsample target is 8-bit, so HDR values above 1.0 would clip.
// Identity below k; above k a log curve maps (k, m] to (k, 1], decode is the exact inverse (code 255 -> m).
// m = largest value the post-levels intermediate holds: tone map peak / graphics white, gamma 2.2 encoded
// (RenderIntermediatePass scales by diffuse/graphics and encodes 2.2; the tone mapper peaks at peak/diffuse).
static const float DOF_KNEE = 0.8f;

float DofMax() {
  return RENODX_TONE_MAP_TYPE != 0.f ? max(1.f, pow(RENODX_PEAK_WHITE_NITS / RENODX_GRAPHICS_WHITE_NITS, 1.f / 2.2f)) : 1.f;
}

float3 DofEncode(float3 x) {
  float m = DofMax();
  x = clamp(x, 0.f, m);
  return x <= DOF_KNEE ? x : DOF_KNEE + (1.f - DOF_KNEE) * log2(x / DOF_KNEE) / log2(m / DOF_KNEE);
}

float3 DofDecode(float3 y) {
  float m = DofMax();
  return y <= DOF_KNEE ? y : DOF_KNEE * exp2((min(y, 1.f) - DOF_KNEE) / (1.f - DOF_KNEE) * log2(m / DOF_KNEE));
}

#endif

#endif  // SRC_GAMES_DEADRISING_SHARED_H_
