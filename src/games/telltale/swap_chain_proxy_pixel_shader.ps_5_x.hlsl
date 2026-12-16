#include "./shared.h"
#include "./luma.hlsli"

Texture2D t0 : register(t0);
SamplerState s0 : register(s0);

// Input: linear BT.709, 1 = game paper white (the game's post chain is linear, see addon.cpp).
// Output follows Luma's display composition and Luma_Telltale_Output.hlsl.
float4 main(float4 vpos: SV_POSITION, float2 uv: TEXCOORD0)
    : SV_TARGET {
  float4 source = t0.Sample(s0, uv);
  float3 color = source.rgb;

  if (shader_injection.display_mode < 0.5) {
    // SDR: the vanilla sRGB encode the game got from its back buffer view
    float3 encoded = linear_to_sRGB_gamma(saturate(color));
    if (shader_injection.dithering > 0.5) {
      ApplyDithering(encoded, uv, 8u, shader_injection.frame_index);
    }
    return float4(saturate(encoded), source.a);
  }

  // HDR10: the game was graded for an sRGB encode shown on a gamma 2.2 display, so correct the 0-1 range the same way (gamma correction type 1).
  float3 color_in_excess = color - saturate(color);
  color = gamma_to_linear(linear_to_sRGB_gamma(saturate(color)));
  color += color_in_excess;

  color *= shader_injection.diffuse_white_nits / sRGB_WhiteLevelNits;
  float3 pq = Linear_to_PQ_Positive(max(BT709_To_BT2020(color) * (sRGB_WhiteLevelNits / HDR10_MaxWhiteNits), 0.0));
  ApplyDithering(pq, uv, 10u, shader_injection.frame_index);
  return float4(pq, source.a);
}
