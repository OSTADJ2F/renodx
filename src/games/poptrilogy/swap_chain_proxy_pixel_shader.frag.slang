#include "./shared.h"

[[vk::binding(0, 0)]]
Texture2D t0 : register(t0);
[[vk::binding(1, 0)]]
SamplerState s0 : register(s0);
float4 main(float4 vpos: SV_POSITION, float2 uv: TEXCOORD0)
    : SV_TARGET {
  float4 outputColor = t0.Sample(s0, uv);

  // Vanilla is untouched up to paper white; highlights above it roll off toward peak (C-infinity, ratio-preserving).
  // Gamut expansion may leave negative BT.709 channels; DecodeColor/EncodeColor (SignPow/CopySign) and SwapChainPass
  // (matrix to BT.2020, then GamutCompress) preserve them, so they reach the display as wide-gamut colors.
  renodx::draw::Config config = renodx::draw::BuildConfig();
  float peak_ratio = RENODX_PEAK_WHITE_NITS / RENODX_DIFFUSE_WHITE_NITS;
  renodx::color::grade::Config grade_config = renodx::color::grade::config::Create(
      shader_injection.grade_exposure,
      shader_injection.grade_highlights,
      shader_injection.grade_shadows,
      shader_injection.grade_contrast,
      0.10f * pow(shader_injection.grade_flare, 10.f),
      shader_injection.grade_saturation,
      0.f,
      0.f,
      0.f,
      renodx::color::grade::config::hue_correction_type::INPUT,
      -(shader_injection.grade_highlight_saturation - 1.f));
  bool grade_active = shader_injection.grade_exposure != 1.f || shader_injection.grade_highlights != 1.f || shader_injection.grade_shadows != 1.f || shader_injection.grade_contrast != 1.f || shader_injection.grade_saturation != 1.f || shader_injection.grade_highlight_saturation != 1.f || shader_injection.grade_flare != 0.f;
  [branch]
  if (grade_active || peak_ratio > 1.f || shader_injection.gamut_expansion > 0.f || shader_injection.hue_correction > 0.f || shader_injection.blowout > 0.f) {
    float3 linear_color = renodx::draw::DecodeColor(outputColor.xyz, config.swap_chain_decoding);
    [branch]
    if (max(linear_color.r, max(linear_color.g, linear_color.b)) > 1.f) {
      // Reference is the original game's per-channel clamp; pixels at or below 1 already equal it.
      float3 reference = renodx::draw::DecodeColor(min(outputColor.xyz, 1.f), config.swap_chain_decoding);
      int hue_processor = int(shader_injection.hue_processor);
      [branch]
      if (shader_injection.hue_correction > 0.f) {
        linear_color = renodx::color::correct::Hue(linear_color, reference, shader_injection.hue_correction, hue_processor);
      }
      [branch]
      if (shader_injection.blowout > 0.f) {
        linear_color = renodx::color::correct::Chrominance(linear_color, reference, shader_injection.blowout, 0.f, hue_processor);
      }
    }
    [branch]
    if (grade_active) {
      linear_color = renodx::color::grade::config::ApplyUserColorGrading(linear_color, grade_config);
    }
    [branch]
    if (shader_injection.gamut_expansion > 0.f) {
      // OKLab chroma boost weighted by chroma and luminance (from ffxiv extendGamut), clamped to AP1.
      float3 oklab = renodx::color::oklab::from::BT709(linear_color);
      float chroma = length(oklab.yz);
      float weight = (1.f - exp(-4.f * chroma)) * (1.f - exp(-4.f * oklab.x * oklab.x)) * shader_injection.gamut_expansion;
      oklab.yz *= 1.f + weight;
      float3 ap1 = max(0.f, renodx::color::ap1::from::BT709(renodx::color::bt709::from::OkLab(oklab)));
      linear_color = renodx::color::bt709::from::AP1(ap1);
    }
    [branch]
    if (peak_ratio > 1.f) {
      linear_color = renodx::tonemap::c_infinity_rolloff::MaxChannel(linear_color, peak_ratio, 1.f, shader_injection.tone_map_shoulder_strength);
    }
    outputColor.xyz = renodx::draw::EncodeColor(linear_color, config.swap_chain_decoding);
  }

  outputColor.xyz = renodx::draw::SwapChainPass(outputColor.xyz, config);

  return outputColor;
}
