#include "./shared.h"

cbuffer _Globals : register(b0) {
  float XfGridEnvLightDelta : packoffset(c287);
}

SamplerState XfGridEnvLightSampler_s : register(s0);
Texture2D<float4> XfGridEnvLightTexture : register(t0);

// Source intends a 2x2 box at (+-d,+-d); its comma-operator offsets collapsed to 2 diagonal taps. Fixed here.
void main(
    float4 v0: SV_POSITION0,
    float2 v1: TEXCOORD0,
    out float4 o0: SV_Target0) {
  float d = XfGridEnvLightDelta;
  float4 col = XfGridEnvLightTexture.Sample(XfGridEnvLightSampler_s, v1.xy + float2(-d, -d));
  col += XfGridEnvLightTexture.Sample(XfGridEnvLightSampler_s, v1.xy + float2(d, -d));
  col += XfGridEnvLightTexture.Sample(XfGridEnvLightSampler_s, v1.xy + float2(-d, d));
  col += XfGridEnvLightTexture.Sample(XfGridEnvLightSampler_s, v1.xy + float2(d, d));
  o0 = col * 0.25f;
}
