#include "./shared.h"

cbuffer _Globals : register(b0) {
  float4 gXfGradateColor : packoffset(c51) = {1, 1, 1, 1};
  float gXfFocus : packoffset(c68.y);
  float gXfNear : packoffset(c68.z);
  float gXfFar : packoffset(c68.w);
  float gXfFarBlurLimit : packoffset(c69) = {1};
  float gXfNearBlurLimit : packoffset(c69.y) = {1};
}

SamplerState PointSampler0_s : register(s0);
SamplerState PointSampler1_s : register(s1);
SamplerState LinearSampler2_s : register(s2);
Texture2D<float4> XfPointTex0 : register(t0);
Texture2D<float4> XfPointTex1 : register(t1);
Texture2D<float4> XfLinearTex2 : register(t2);

void main(
    float4 v0: SV_POSITION0,
    float4 v1: COLOR0,
    float2 v2: TEXCOORD0,
    float2 w2: TEXCOORD1,
    out float4 o0: SV_Target0) {
  float depth = XfPointTex1.Sample(PointSampler1_s, v2.xy).x;

  float coc;
  if (depth < gXfFocus) {
    coc = (depth - gXfFocus) / (gXfFocus - gXfNear);
    coc = max(coc, -gXfNearBlurLimit);
    coc = min(coc, 0.f);
  } else {
    coc = (depth - gXfFocus) / (gXfFar - gXfFocus);
    coc = max(coc, 0.f);
    coc = min(gXfFarBlurLimit, coc);
  }

  float blur = 0.5f + 0.5f * coc;
  float t = 2.f * blur - 1.f;

  float3 base = XfPointTex0.Sample(PointSampler0_s, v2.xy).rgb;
  float3 linear2 = XfLinearTex2.Sample(LinearSampler2_s, w2.xy).rgb;
  if (RENODX_TONE_MAP_TYPE != 0) {
    linear2 = DofDecode(linear2);
  }
  float3 gradate = gXfGradateColor.rgb * linear2;

  o0.rgb = base + abs(t) * (gradate - base);
  o0.a = 1.f;
}
