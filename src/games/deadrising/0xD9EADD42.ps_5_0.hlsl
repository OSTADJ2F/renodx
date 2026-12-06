// OceanPS (XfWater.fx:305): original ocean surface shader with the mod's water fixes and HDR changes (NOTES.md "Bug fixes 1-5"); not a 1:1 baseline.
#include "./shared.h"

cbuffer _Globals : register(b0) {
  float4 gXfFresnelFactor : packoffset(c273);
  float3 gXfEyePos : packoffset(c31);
  float2 gXfScreenOfs : packoffset(c47);
  float2 gXfScreenScale : packoffset(c47.z);
  bool gXfFogEnable : packoffset(c279.z);
  float4 gXfFogFactor : packoffset(c280);
  float4 gXfFogColor : packoffset(c281);
  float XfWaterHdrMultiplier : packoffset(c288.z);
  float4 XfWaterDeepColor : packoffset(c289);
  float4 XfWaterShallowColor : packoffset(c290);
  float4 XfWaterReflectionColor : packoffset(c291);
  float XfWaterReflectionAmount : packoffset(c293);
  float XfWaterAmount : packoffset(c293.y);
  float3 XfWaterTransparency : packoffset(c294);
  bool XfWaterDepthEnable : packoffset(c295.z);
  float XfWaterCubeMapLod : packoffset(c295.w);
}

SamplerState XfWaterNormalMapSampler_s : register(s0);
SamplerState XfWaterCubeMapSampler_s : register(s1);
SamplerState XfWaterZBufferSampler_s : register(s2);
Texture2D<float4> XfWaterNormalMapTex : register(t0);
TextureCube<float4> XfWaterCubeMapTex : register(t1);
Texture2D<float4> XfWaterZBufferTex : register(t2);

float getFresnel(float3 normal, float3 eye) {
  float fresnel = pow(1.0f - dot(normal, eye), 5.0f);
  return fresnel * gXfFresnelFactor.x + gXfFresnelFactor.y;
}

void main(
    float4 v0: SV_POSITION0,
    float4 v1: TEXCOORD0,
    float4 v2: TEXCOORD1,
    float4 v3: TEXCOORD2,
    float4 v4: TEXCOORD3,
    float4 v5: TEXCOORD4,
    float4 v6: TEXCOORD5,
    float4 v7: TEXCOORD6,
    float3 v8: TEXCOORD7,
    out float4 o0: SV_Target0) {
  // sum normal maps, transform tangent to world
  float3 t0 = XfWaterNormalMapTex.Sample(XfWaterNormalMapSampler_s, v5.xy).xyz;
  float3 t1 = XfWaterNormalMapTex.Sample(XfWaterNormalMapSampler_s, v5.zw).xyz;
  float3 t2 = XfWaterNormalMapTex.Sample(XfWaterNormalMapSampler_s, v6.xy).xyz;
  float3 N = t0 + t1 + t2;
  float3 Nw = normalize(float3(dot(v2.xyz, N), dot(v3.xyz, N), dot(v4.xyz, N)));

  float3 eyeVector = gXfEyePos - v8.xyz;

  // reflection
  float3 E = normalize(eyeVector);
  float3 R = reflect(-E, Nw);

  float4 reflection = XfWaterCubeMapTex.SampleLevel(XfWaterCubeMapSampler_s, R, XfWaterCubeMapLod);
  // hdr effect (multiplier in alpha channel)
  reflection.rgb /= max(reflection.a, 1.f / 255.f);  // RGBI decode floor, as XfGlobal decodeRGBI
  reflection.rgb *= (1.0 + /*reflection.a**/XfWaterHdrMultiplier);

  // fresnel - could use 1D tex lookup for this
  float facing = 1.0 - max(dot(E, Nw), 0);
  float fresnel = 1.0 - saturate(getFresnel(Nw, -E));

  float4 waterColor = lerp(XfWaterDeepColor, XfWaterShallowColor, facing);
  float4 final = lerp(waterColor * XfWaterAmount, reflection * XfWaterReflectionColor * XfWaterReflectionAmount, fresnel);
  final.a = 1.0f;

  // fog
  float wDistEye = length(eyeVector.xyz);
  float fogfactor = 0.0f;
  float blendFactor = 1.0; // gXfBlendFactor
  [branch] if (gXfFogEnable) {
    fogfactor = max(min((wDistEye - gXfFogFactor.x) * gXfFogFactor.z, gXfFogColor.a), 0) * blendFactor;
  }

  float alpha;
  [branch] if (XfWaterDepthEnable) {
    float2 tex = (v7.xy / v7.w + gXfScreenOfs) * gXfScreenScale;

    float r = 1.0 - XfWaterZBufferTex.Sample(XfWaterZBufferSampler_s, tex).x;
    float a = XfWaterTransparency.y / (XfWaterTransparency.x - XfWaterTransparency.y);
    float depth = -(a * XfWaterTransparency.x) / (a + r);
    alpha = saturate((-depth - v7.w) / XfWaterTransparency.z);
  } else {
    alpha = 1;
  }

  o0 = float4(lerp(final.rgb, gXfFogColor.rgb, fogfactor), alpha);
}
