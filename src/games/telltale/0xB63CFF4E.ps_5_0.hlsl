// Batman: The Telltale Series / The Enemy Within final pass. TONEMAP_TYPE 0 is the baseline (vanilla math, untouched).
#include "./final.hlsli"

Texture2D<float4> t0 : register(t0);

SamplerState s0_s : register(s0);

cbuffer cb0 : register(b0) {
  float4 cb0[19];
}

void main(
    float4 v0: SV_Position0,
    float2 v1: TEXCOORD0,
    out float4 o0: SV_Target0) {
  float4 r0;

  r0.xyzw = t0.Sample(s0_s, v1.xy).xyzw;
#if TONEMAP_TYPE == 0
  r0.xyz = saturate(r0.xyz * cb0[18].yyy + cb0[18].zzz);
  o0.w = r0.w;
  r0.xyz = log2(r0.xyz);
  r0.xyz = cb0[18].www * r0.xyz;
  o0.xyz = exp2(r0.xyz);
#else
  o0.xyz = ModFinal(r0.xyz, cb0[18].yzw, v0.xy);
  o0.w = r0.w;
#endif
  return;
}
