#include "./shared.h"

cbuffer _Globals : register(b0) {
  float gXfFocus : packoffset(c68.y);
}

SamplerState PointSampler0_s : register(s0);
SamplerState PointSampler1_s : register(s1);
Texture2D<float4> XfPointTex0 : register(t0);
Texture2D<float4> XfPointTex1 : register(t1);

void main(
    float4 v0: SV_POSITION0,
    float4 v1: COLOR0,
    float2 v2: TEXCOORD0,
    out float4 o0: SV_Target0) {
  float3 color = XfPointTex0.Sample(PointSampler0_s, v2.xy).xyz;
  float depth = XfPointTex1.Sample(PointSampler1_s, v2.xy).x;

  o0.rgb = RENODX_TONE_MAP_TYPE != 0 ? DofEncode(max(0.f, color)) : color;
  o0.a = gXfFocus < depth ? 1.f : depth;
}
