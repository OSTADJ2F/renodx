#include "./bloom_common.hlsli"
#include "./shared.h"

cbuffer _Globals : register(b0) {
  float4 gXfScaleColor : packoffset(c61) = {1, 1, 1, 1};
}

SamplerState PointSampler0_s : register(s0);
SamplerState LinearSampler1_s : register(s1);
SamplerState LinearSampler2_s : register(s2);
SamplerState LinearSampler3_s : register(s3);
Texture2D<float4> XfPointTex0 : register(t0);
Texture2D<float4> XfLinearTex1 : register(t1);
Texture2D<float4> XfLinearTex2 : register(t2);
Texture2D<float4> XfLinearTex3 : register(t3);
// FFT convolution of the scene (linear light), bound by the addon in FFT bloom mode (bloom_fft.hpp).
Texture2D<float4> FftConvolved : register(t4);

void main(
    float4 v0: SV_POSITION0,
    float4 v1: COLOR0,
    float2 v2: TEXCOORD0,
    float2 w2: TEXCOORD1,
    out float4 o0: SV_Target0) {
  float3 scene = XfPointTex0.Sample(PointSampler0_s, v2.xy).rgb;

  if (shader_injection.custom_bloom_fft_active != 0.f) {
    // The convolved image is bilinearly sampled from the scene rectangle of the working buffer, clamped to texel centres inside it.
    float4 buffer_rect = float4(shader_injection.custom_bloom_rect_x, shader_injection.custom_bloom_rect_y, shader_injection.custom_bloom_rect_width, shader_injection.custom_bloom_rect_height);
    float2 position = clamp(buffer_rect.xy + v2.xy * buffer_rect.zw, buffer_rect.xy + 0.5f, buffer_rect.xy + buffer_rect.zw - 0.5f);
    float2 texel = position - 0.5f;
    int2 texel_floor = int2(floor(texel));
    float2 weight = texel - float2(texel_floor);
    float3 convolved = lerp(
        lerp(FftConvolved.Load(int3(texel_floor, 0)).rgb, FftConvolved.Load(int3(texel_floor + int2(1, 0), 0)).rgb, weight.x),
        lerp(FftConvolved.Load(int3(texel_floor + int2(0, 1), 0)).rgb, FftConvolved.Load(int3(texel_floor + int2(1, 1), 0)).rgb, weight.x),
        weight.y);

    // Energy-conserving blend in linear light. Replaces the game's bloom, star and ghost adds.
    float3 blended = lerp(Gamma22Decode(scene), max(convolved, 0.f), shader_injection.custom_bloom_strength);
    o0 = float4(Gamma22Encode(max(blended, 0.f)), 1.f);
    return;
  }

  float3 bloom = XfLinearTex1.Sample(LinearSampler1_s, w2.xy).rgb;
  float3 star = XfLinearTex2.Sample(LinearSampler2_s, w2.xy).rgb;
  float3 ghost = XfLinearTex3.Sample(LinearSampler3_s, w2.xy).rgb;

  if (shader_injection.custom_bloom_type == 1.f) {
    // Vanilla+: the game's own bloom, ghost and star added in linear light instead of gamma space.
    float3 vanilla_bloom = gXfScaleColor.x * bloom + gXfScaleColor.y * ghost + gXfScaleColor.z * star;
    o0 = float4(Gamma22Encode(Gamma22Decode(scene) + Gamma22Decode(max(vanilla_bloom, 0.f))), 1.f);
    return;
  }

  scene += gXfScaleColor.x * bloom;
  scene += gXfScaleColor.y * ghost;
  scene += gXfScaleColor.z * star;
  o0 = float4(scene, 1.f);
}
