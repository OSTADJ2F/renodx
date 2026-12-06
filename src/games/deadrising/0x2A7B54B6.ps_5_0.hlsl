// XfFilter levels (XfFilter.fx:1808): in/out black-white remap + per-channel gamma.
#include "./shared.h"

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

static const float TONE_MAP_TYPE_C_INFINITY = 4.f;
static const float CINF_STRENGTH = 1.5f;
static const float CINF_SCALING_MAX_CHANNEL = 0.f;
static const float CINF_SCALING_LUMINANCE = 1.f;
static const float CINF_SCALING_PER_CHANNEL = 2.f;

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
    if (RENODX_TONE_MAP_TYPE == TONE_MAP_TYPE_C_INFINITY) {
      float3 decoded = LevelsDecode(o0.rgb);
      float3 graded = renodx::color::grade::UserColorGrading(
          decoded,
          RENODX_TONE_MAP_EXPOSURE,
          RENODX_TONE_MAP_HIGHLIGHTS,
          RENODX_TONE_MAP_SHADOWS,
          RENODX_TONE_MAP_CONTRAST,
          RENODX_TONE_MAP_SATURATION);
      float peak = RENODX_PEAK_WHITE_NITS / RENODX_DIFFUSE_WHITE_NITS;
      float anchor = min(CUSTOM_CINF_ANCHOR, CUSTOM_CINF_ANCHOR * peak);
      if (CUSTOM_CINF_SCALING == CINF_SCALING_MAX_CHANNEL) {
        graded = renodx::tonemap::c_infinity_rolloff::MaxChannel(graded, peak, anchor, CINF_STRENGTH);
      } else if (CUSTOM_CINF_SCALING == CINF_SCALING_LUMINANCE) {
        float y = renodx::color::y::from::BT709(graded);
        float y_rolled = renodx::tonemap::CInfinityRollOff(y, peak, anchor, CINF_STRENGTH);
        graded *= y > 0.f ? y_rolled / y : 1.f;
      } else {
        graded = renodx::tonemap::CInfinityRollOff(graded, (float3)peak, (float3)anchor, CINF_STRENGTH);
      }
      renodx::draw::Config config = renodx::draw::BuildConfig();
      config.gamma_correction = renodx::draw::GAMMA_CORRECTION_NONE;
      o0.rgb = renodx::draw::RenderIntermediatePass(graded, config);
    } else {
      o0.rgb = renodx::draw::RenderIntermediatePass(renodx::draw::ToneMapPass(renodx::color::srgb::DecodeSafe(o0.rgb)));
    }
  }
  o0.a = color.a;
}
