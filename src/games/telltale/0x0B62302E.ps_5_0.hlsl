// The Walking Dead Definitive Series - bloom prefilter 0x0B62302E. Vanilla 1:1 baseline.
// Writes RGBM: rgb = color * 0.5 / M, a = M, where M is the max channel quantized to 8 bits.
// HDR (bloom.hlsli): writes plain linear color with a constant a = 0.5, so the composite's rgb * 2 * a decode returns the color exactly
// and the blurs run on real values. Match Vanilla clamps the source to 1 and the result to 2, like the original 8 bit buffers.
// SDR runs the vanilla code above unchanged.

#include "./bloom.hlsli"

cbuffer cb0 : register(b0) {
  float4 cb0[8];
}

cbuffer cb1 : register(b1) {
  float4 cb1[10];
}

SamplerState s0 : register(s0);
SamplerState s1 : register(s1);
Texture2D<float4> t0 : register(t0);
Texture2D<float4> t1 : register(t1);

void main(
    float2 v0: TEXCOORD0,
    float4 v1: SV_Position0,
    out float4 o0: SV_Target0) {
  if (BLOOM_HDR) {
    float3 scene = t0.Sample(s0, v0.xy).xyz;
    const bool match_vanilla = shader_injection.bloom_match_vanilla != 0.f;
    // Vanilla's source was an 8 bit buffer, so values above 1 never existed there
    if (match_vanilla) {
      scene = min(scene, 1.0);
    }
    scene *= cb0[7].z;

    float mask = t1.Sample(s1, v0.xy).x * cb0[7].z;
    float avg = dot(scene, float3(0.333333, 0.333333, 0.333333));
    float w = max(mask, saturate(avg - cb1[9].z) * cb1[9].w);
    float3 bloom = scene * w;
    // Vanilla's RGBM encode maxed out at 2 (M <= 1 with color * 0.5)
    if (match_vanilla) {
      bloom = min(bloom, 2.0);
    }
    o0.xyz = bloom;
    o0.w = 0.5;
  } else {
    float mask = t1.Sample(s1, v0.xy).x * cb0[7].z;
    float3 scene = t0.Sample(s0, v0.xy).xyz * cb0[7].z;
    float avg = dot(scene, float3(0.333333, 0.333333, 0.333333));
    float w = max(mask, saturate(avg - cb1[9].z) * cb1[9].w);
    float3 color = (scene * w) * 0.5;
    float m = max(color.x, max(color.y, max(color.z, 0.000001)));
    float M = ceil(min(m, 1.0) * 255.0) * 0.003922;
    o0.xyz = color / M;
    o0.w = M;
  }
}
