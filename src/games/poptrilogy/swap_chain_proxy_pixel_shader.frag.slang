#include "./shared.h"

[[vk::binding(0, 0)]]
Texture2D t0 : register(t0);
[[vk::binding(1, 0)]]
SamplerState s0 : register(s0);
float4 main(float4 vpos: SV_POSITION, float2 uv: TEXCOORD0)
    : SV_TARGET {
  float4 outputColor = t0.Sample(s0, uv);

  // Vanilla is untouched up to paper white; highlights above it roll off toward peak (C-infinity, ratio-preserving).
  renodx::draw::Config config = renodx::draw::BuildConfig();
  float peak_ratio = RENODX_PEAK_WHITE_NITS / RENODX_DIFFUSE_WHITE_NITS;
  [branch]
  if (peak_ratio > 1.f) {
    float3 linear_color = renodx::draw::DecodeColor(outputColor.xyz, config.swap_chain_decoding);
    linear_color = renodx::tonemap::c_infinity_rolloff::MaxChannel(linear_color, peak_ratio, 1.f, 1.5f);
    outputColor.xyz = renodx::draw::EncodeColor(linear_color, config.swap_chain_decoding);
  }

  outputColor.xyz = renodx::draw::SwapChainPass(outputColor.xyz, config);

  return outputColor;
}
