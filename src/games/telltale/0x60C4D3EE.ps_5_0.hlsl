// The Walking Dead: The Telltale Definitive Series final pass. TONEMAP_TYPE 0 is the baseline (vanilla math, untouched).
#include "./final.hlsli"

Texture2D<float4> t0 : register(t0);

SamplerState s0_s : register(s0);

cbuffer cb0 : register(b0) {
  float4 cb0[24];
}

void main(
    float4 v0: SV_Position0,
    float2 v1: TEXCOORD0,
    out float4 o0: SV_Target0) {
  float4 r0;

  r0.xyz = t0.Sample(s0_s, v1.xy).xyz;
#if TONEMAP_TYPE == 0
  r0.xyz = saturate(r0.xyz * cb0[23].yyy + cb0[23].zzz);
  r0.xyz = log2(r0.xyz);
  r0.xyz = cb0[23].www * r0.xyz;
  o0.xyz = exp2(r0.xyz);
#else
  o0.xyz = ModFinal(r0.xyz, cb0[23].yzw, v0.xy);
#endif
  o0.w = 1;
  return;
}
