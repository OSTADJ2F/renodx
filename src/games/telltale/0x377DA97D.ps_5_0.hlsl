// The Walking Dead Definitive Series - bloom composite 0x377DA97D. Vanilla 1:1 baseline.
// Decodes each RGBM mip (t1..t4) as rgb * 2 * a, sums them with scene t0 * cb0[7].z and multiplies by cb0[7].y.
// HDR (bloom.hlsli): samples the mips with a bicubic B-spline. SDR runs the vanilla code below unchanged.

#include "./bloom.hlsli"

cbuffer cb0 : register(b0) {
  float4 cb0[8];
}

SamplerState s0 : register(s0);
SamplerState s1 : register(s1);
SamplerState s2 : register(s2);
SamplerState s3 : register(s3);
SamplerState s4 : register(s4);
Texture2D<float4> t0 : register(t0);
Texture2D<float4> t1 : register(t1);
Texture2D<float4> t2 : register(t2);
Texture2D<float4> t3 : register(t3);
Texture2D<float4> t4 : register(t4);

void main(
    float2 v0: TEXCOORD0,
    float4 v1: SV_Position0,
    out float4 o0: SV_Target0) {
  if (BLOOM_HDR) {
    float3 bloom = SampleBloomMips(t1, s1, t2, s2, t3, s3, t4, s4, v0.xy);
    float3 scene = t0.Sample(s0, v0.xy).xyz;
    float3 acc = bloom + scene * cb0[7].z;
    o0.xyz = acc * cb0[7].y;
    o0.w = 1.0;
  } else {
    float4 r0 = t2.Sample(s2, v0.xy);
    r0.w = r0.w + r0.w;
    float3 acc = r0.xyz * r0.w;

    float4 r1 = t1.Sample(s1, v0.xy);
    float a1 = r1.w + r1.w;
    acc = r1.xyz * a1 + acc;

    r1 = t3.Sample(s3, v0.xy);
    a1 = r1.w + r1.w;
    acc = r1.xyz * a1 + acc;

    r1 = t4.Sample(s4, v0.xy);
    a1 = r1.w + r1.w;
    acc = r1.xyz * a1 + acc;

    float3 scene = t0.Sample(s0, v0.xy).xyz;
    acc = scene * cb0[7].z + acc;
    o0.xyz = acc * cb0[7].y;
    o0.w = 1.0;
  }
}
