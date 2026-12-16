// XfFilter levels (XfFilter.fx:1808): in/out black-white remap + per-channel gamma.
#include "./shared.h"
#include "./prism/prism.hlsl"
#include "./prism_primaries.hlsli"

static const float LEVELS_DECODE_GAMMA = 2.2f;

cbuffer _Globals : register(b0) {
  float3 gXfInBlack : packoffset(c126);
  float3 gXfInGamma : packoffset(c127);
  float3 gXfInWhite : packoffset(c128);
  float3 gXfOutBlack : packoffset(c129);
  float3 gXfOutWhite : packoffset(c130);
}

float3 LevelsGamma(float3 color) {
  float3 levels = (color - gXfInBlack) / (gXfInWhite - gXfInBlack);
  levels = levels * (gXfOutWhite - gXfOutBlack) + gXfOutBlack;
  if (RENODX_TONE_MAP_TYPE == 0) {
    levels = saturate(levels);
  } else {
    levels = max(0.f, levels);  // RenoDX: keep highlights above 1
  }

  float3 gamma_rgb = exp2(log2(levels) * gXfInGamma);
  if (CUSTOM_GAMMA_MODE >= 1.f) {
    float3 xbox_blend = min(6.56649017f * gamma_rgb + 0.311464995f, 1.f);
    float3 xbox_linear = 0.541900992f * gamma_rgb;
    float3 xbox_power = exp2(log2(gamma_rgb) * 1.13464999f) * (1.f - exp2(-13.5305405f * gamma_rgb));
    gamma_rgb = lerp(xbox_linear, xbox_power, xbox_blend);
  }
  return gamma_rgb;
}

// Gamma-space scene to linear (the 2.2 decode replaces sRGB decode + post-rolloff 2.2 correction).
float3 LevelsDecode(float3 gamma_rgb) {
  return renodx::color::gamma::DecodeSafe(gamma_rgb, LEVELS_DECODE_GAMMA);
}

SamplerState PointSampler0_s : register(s0);
Texture2D<float4> XfPointTex0 : register(t0);

void main(
    float4 v0: SV_POSITION0,
    float4 v1: COLOR0,
    float2 v2: TEXCOORD0,
    out float4 o0: SV_Target0) {
  float4 color = XfPointTex0.Sample(PointSampler0_s, v2.xy);

  o0.rgb = LevelsGamma(color.rgb);
  if (RENODX_TONE_MAP_TYPE != 0) {
    // RenoDX: unclipped gamma 2.2 scene -> linear -> HDR tone map -> output encoding
    const renodx::tonemap::prism::Config config = renodx::tonemap::prism::config::CreateResolved(
        RENODX_PEAK_WHITE_NITS / RENODX_DIFFUSE_WHITE_NITS,
        shader_injection.prism_anchor_in,
        shader_injection.prism_anchor_out,
        DEADRISING_PRISM_INSET,
        DEADRISING_PRISM_OUTSET,
        DEADRISING_PRISM_INSET_TO_XYZ,
        shader_injection.prism_compression,
        shader_injection.prism_contrast_mode == 0.f ? renodx::tonemap::prism::CONTRAST_FUNCTION_POW : renodx::tonemap::prism::CONTRAST_FUNCTION_ANCHORED,
        shader_injection.prism_highlight_intensity,
        shader_injection.prism_shadow_brightness,
        shader_injection.prism_contrast,
        shader_injection.prism_saturation,
        shader_injection.prism_highlight_saturation,
        shader_injection.prism_blowout,
        shader_injection.prism_deep_shadow,
        shader_injection.prism_highlight_definition,
        shader_injection.prism_shadow_softness,
        shader_injection.prism_white_clip,
        shader_injection.prism_shoulder == 0.f ? renodx::tonemap::prism::SHOULDER_CINFINITY_REINHARD : renodx::tonemap::prism::SHOUDER_CINFINITY_ROLLOFF,
        renodx::tonemap::prism::GAMUT_CLIP_BT2020);
    float3 graded = renodx::tonemap::prism::BT709(LevelsDecode(o0.rgb) * exp2(shader_injection.prism_exposure), config);
    renodx::draw::Config draw_config = renodx::draw::BuildConfig();
    draw_config.gamma_correction = renodx::draw::GAMMA_CORRECTION_NONE;
    o0.rgb = renodx::draw::RenderIntermediatePass(graded, draw_config);
  }
  o0.a = color.a;
}
