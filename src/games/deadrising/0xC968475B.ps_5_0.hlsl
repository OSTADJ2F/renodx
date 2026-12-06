// UnderWaterPS (XfWater.fx:541): original underwater filter shader with the mod's water fixes and HDR changes (NOTES.md "Bug fixes 1-5"); not a 1:1 baseline.
#include "./shared.h"

#define NWAVES 2

cbuffer _Globals : register(b0) {
  float4x4 gXfViewProjI : packoffset(c23);
  row_major float3x4 gXfWorld : packoffset(c4);
  float3 gXfEyePos : packoffset(c31);
  float2 gXfScreenOfs : packoffset(c47);
  float2 gXfScreenScale : packoffset(c47.z);
  float XfWaterTime : packoffset(c287);
  float XfWaterAmp : packoffset(c293.z);
  float XfWaterFreq : packoffset(c293.w);
  float4 XfWaterDeepColor : packoffset(c289);
  float4 XfWaterShallowColor : packoffset(c290);
  float4 XfWaterCausticsColor : packoffset(c292);
  float2 XfWaterScattering : packoffset(c295);
  float XfWaterFilterHeightOffset : packoffset(c296.w);
  float4 XfWaterFilterRange : packoffset(c297);
  bool XfWaterCausticsEnable : packoffset(c298);
  float XfWaterCausticsScale : packoffset(c298.y);
  float XfWaterCausticsFluctuation : packoffset(c298.z);
}

SamplerState XfWaterCausticsSampler_s : register(s0);
SamplerState XfWaterSceneBufferSampler_s : register(s1);
SamplerState XfWaterZBufferSampler_s : register(s2);
Texture2D<float4> XfWaterCausticsTex : register(t0);
Texture2D<float4> XfWaterSceneBufferTex : register(t1);
Texture2D<float4> XfWaterZBufferTex : register(t2);

struct Wave {
  float freq;  // 2*PI / wavelength
  float amp;   // amplitude
  float phase; // speed * 2*PI / wavelength
  float2 dir;
};

float evaluateWave(Wave w, float2 pos, float t) {
  return w.amp * sin(dot(w.dir, pos) * w.freq + t * w.phase);
}

float4 caustics(float2 pos, float depth) {
  float2 caustics_coord = pos / XfWaterCausticsScale;
  float2 sincos_d;
  sincos(XfWaterTime * XfWaterCausticsFluctuation / 10.0, sincos_d.y, sincos_d.x);
  float4 col = XfWaterCausticsTex.Sample(XfWaterCausticsSampler_s, caustics_coord + sincos_d);
  sincos(-XfWaterTime * XfWaterCausticsFluctuation * 0.37 / 10.0, sincos_d.y, sincos_d.x);
  col += XfWaterCausticsTex.Sample(XfWaterCausticsSampler_s, caustics_coord * 0.77 + sincos_d);
  return col * XfWaterCausticsColor;
}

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
    out float4 o0: SV_Target0) {
  // world position of the screen pixel
  float2 tex = (v1.xy + gXfScreenOfs) * gXfScreenScale;

  float vz = 1.0 - XfWaterZBufferTex.Sample(XfWaterZBufferSampler_s, tex).x;

  float4 wpos = mul(float4(v1.xy, vz, 1), gXfViewProjI);
  float3 worldPos = wpos.xyz / wpos.w;

  clip(worldPos.xz - XfWaterFilterRange.xy);
  clip(XfWaterFilterRange.zw - worldPos.xz);

  // height of the water surface directly above
  Wave wave[NWAVES] = {
    { 1.0, 1.0, 0.5, float2(-1, 0) },
    { 2.0, 0.5, 1.3, float2(-0.7, 0.7) }
  };

  wave[0].freq = XfWaterFreq * 0.01f;
  wave[0].amp = XfWaterAmp * 100.0f;
  wave[1].freq = XfWaterFreq * 2.0 * 0.01f;
  wave[1].amp = XfWaterAmp * 0.5 * 100.0f;
  float time = XfWaterTime;

  float water_y = gXfWorld[1][3];
  [loop] for (int i = 0; i < NWAVES; i++) {
    water_y += evaluateWave(wave[i], worldPos.xz, time);
  }
  water_y += XfWaterFilterHeightOffset;

  float depth = water_y - worldPos.y;
  clip(depth);

  float view_distance = distance(gXfEyePos, worldPos);
  float4 scene_color = XfWaterSceneBufferTex.Sample(XfWaterSceneBufferSampler_s, tex);

  // caustics
  [branch] if (XfWaterCausticsEnable) {
    scene_color += caustics(worldPos.xz, depth);
  }

  o0 = scattering(depth, view_distance, max(water_y - gXfEyePos.y, 0), scene_color);
}
