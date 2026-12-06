#include "./shared.h"

cbuffer _Globals : register(b0) {
  float gXfEnvmapBlendFactor : packoffset(c51.z);
  float gXfEnvmapMipLevel : packoffset(c51.y);
}

SamplerState XfSamplerEnvmapCubeMapSource0_s : register(s0);
SamplerState XfSamplerEnvmapCubeMapSource1_s : register(s1);
TextureCube<float4> gXfEnvmapTextureSource0 : register(t0);
TextureCube<float4> gXfEnvmapTextureSource1 : register(t1);

void main(
    float4 v0: SV_POSITION0,
    float3 v1: TEXCOORD0,
    out float4 o0: SV_Target0) {
  float4 col0 = gXfEnvmapTextureSource0.SampleLevel(XfSamplerEnvmapCubeMapSource0_s, v1.xyz, gXfEnvmapMipLevel);
  float4 col1 = gXfEnvmapTextureSource1.SampleLevel(XfSamplerEnvmapCubeMapSource1_s, v1.xyz, gXfEnvmapMipLevel);
  // Cubemaps are RGBI (rgb/max(rgb,1), alpha 1/max): blend decoded radiance, then re-encode (XfGlobal.fx encodeRGBI/decodeRGBI).
  float3 hdr = lerp(col0.rgb / max(col0.a, 1.f / 255.f), col1.rgb / max(col1.a, 1.f / 255.f), gXfEnvmapBlendFactor);
  float y = max(max(hdr.r, max(hdr.g, hdr.b)), 1.f);
  o0 = float4(hdr / y, 1.f / y);
}
