#include "./shared.h"

cbuffer _Globals : register(b0) {
  float gXfGamma : packoffset(c50);
}

SamplerState XfBaseSampler_s : register(s0);
Texture2D<float4> XfBaseMap : register(t0);

void main(
    float4 v0: SV_POSITION0,
    float2 v1: TEXCOORD0,
    out float4 o0: SV_Target0) {
  float4 tex = XfBaseMap.Sample(XfBaseSampler_s, v1.xy);
  float4 color = min(float4(1, 1, 1, 1), tex);
  color.rgb = pow(color.rgb, gXfGamma);
  // HDR: the option's gamma shapes 0-1 only; values above UI white pass through instead of clipping.
  if (RENODX_TONE_MAP_TYPE != 0) color.rgb = tex.rgb > 1.f ? tex.rgb : pow(max(0.f, tex.rgb), gXfGamma);
  o0 = color;
}
