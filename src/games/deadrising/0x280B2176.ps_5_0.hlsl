// OceanBackFacePS (XfWater.fx:446): original back-face (underside) ocean shader with the mod's water fixes and HDR changes (NOTES.md "Bug fixes 1-5"); not a 1:1 baseline.
#include "./shared.h"

#define flexibility 1.333
#define NWAVES 2

cbuffer _Globals : register(b0) {
  float3 gXfEyePos : packoffset(c31);
  float4 XfWaterDeepColor : packoffset(c289);
  float4 XfWaterShallowColor : packoffset(c290);
  float XfWaterHdrMultiplier : packoffset(c288.z);
  float2 XfWaterScattering : packoffset(c295);
  float XfWaterCubeMapLod : packoffset(c295.w);
  bool XfWaterFilterEnable : packoffset(c296.z);
}

SamplerState XfWaterNormalMapSampler_s : register(s0);
SamplerState XfWaterCubeMapSampler_s : register(s1);
Texture2D<float4> XfWaterNormalMapTex : register(t0);
TextureCube<float4> XfWaterCubeMapTex : register(t1);

float4 scattering(float water_depth, float view_distance, float eye_depth, float4 albedo_color) {
  // light reaching the target
  float4 sun_color = lerp(float4(1, 1, 1, 1), XfWaterDeepColor, saturate(water_depth / XfWaterScattering.x));
  float4 diffuse_color = sun_color * albedo_color;
  float4 out_color = lerp(diffuse_color, XfWaterDeepColor, saturate(view_distance / XfWaterScattering.x));

  float mean_depth = (water_depth + eye_depth) * 0.5;
  float4 in_color = lerp(XfWaterShallowColor, float4(0, 0, 0, 0), saturate(mean_depth / XfWaterScattering.x));

  float4 scattered = out_color + in_color * saturate(view_distance / XfWaterScattering.y);
  // HDR: the scene seen through water keeps values above 1 (vanilla saturates); alpha stays saturated.
  return RENODX_TONE_MAP_TYPE != 0 ? float4(max(0.f, scattered.rgb), saturate(scattered.a)) : saturate(scattered);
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
  float3 E = normalize(eyeVector);
  float3 refract_dir = refract(-E, -Nw, flexibility);
  float4 refraction;
  [branch] if (length(refract_dir) > 0) {
    refract_dir = normalize(refract_dir);
    refraction = XfWaterCubeMapTex.SampleLevel(XfWaterCubeMapSampler_s, refract_dir, XfWaterCubeMapLod);
    refraction.rgb *= (1.0 + /*reflection.a**/XfWaterHdrMultiplier);
  } else {
    refraction = 0;
  }

  float facing = 1.0 - max(dot(E, -Nw), 0);
  float4 reflection = lerp(XfWaterDeepColor, XfWaterShallowColor, facing);

  // fresnel
  float cos_a = dot(-Nw, E);
  float cos_b = dot(refract_dir, Nw);
  float rs = (flexibility * cos_b - cos_a) / (flexibility * cos_b + cos_a);
  float rp = (cos_b - flexibility * cos_a) / (cos_b + flexibility * cos_a);
  float fresnel = (saturate(rs * rs) + saturate(rp * rp)) * 0.5;

  float4 water_color = lerp(refraction, reflection, fresnel);
  water_color.a = 1.0f;

  float4 col;
  [branch] if (XfWaterFilterEnable) {
    float view_distance = length(eyeVector);
    col = scattering(0, view_distance, max(v8.y - gXfEyePos.y, 0), water_color);
  } else {
    col = water_color;
  }

  o0 = float4(col.rgb, 1);
}
