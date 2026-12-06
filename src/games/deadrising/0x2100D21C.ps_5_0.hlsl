// OceanRefractPS (XfWater.fx:352): original refracting ocean shader with the mod's water fixes and HDR changes (NOTES.md "Bug fixes 1-5"); not a 1:1 baseline.
#include "./shared.h"

#define flexibility 1.333
#define NWAVES 2

cbuffer _Globals : register(b0) {
  row_major float3x4 gXfWorld : packoffset(c4);
  float4x4 gXfView : packoffset(c7);
  float3 gXfEyePos : packoffset(c31);
  float2 gXfScreenOfs : packoffset(c47);
  float2 gXfScreenScale : packoffset(c47.z);
  float4x4 gXfViewProjI : packoffset(c23);
  float4 gXfFresnelFactor : packoffset(c273);
  bool gXfFogEnable : packoffset(c279.z);
  float4 gXfFogFactor : packoffset(c280);
  float4 gXfFogColor : packoffset(c281);
  float XfWaterTime : packoffset(c287);
  float XfWaterHdrMultiplier : packoffset(c288.z);
  float4 XfWaterDeepColor : packoffset(c289);
  float4 XfWaterShallowColor : packoffset(c290);
  float4 XfWaterReflectionColor : packoffset(c291);
  float4 XfWaterCausticsColor : packoffset(c292);
  float XfWaterReflectionAmount : packoffset(c293);
  float XfWaterAmount : packoffset(c293.y);
  float XfWaterAmp : packoffset(c293.z);
  float XfWaterFreq : packoffset(c293.w);
  float3 XfWaterTransparency : packoffset(c294);
  float2 XfWaterScattering : packoffset(c295);
  bool XfWaterDepthEnable : packoffset(c295.z);
  float XfWaterCubeMapLod : packoffset(c295.w);
  float XfWaterRefractionAmp : packoffset(c296);
  float XfWaterRefractionScale : packoffset(c296.y);
  bool XfWaterFilterEnable : packoffset(c296.z);
  float XfWaterFilterHeightOffset : packoffset(c296.w);
  bool XfWaterCausticsEnable : packoffset(c298);
  float XfWaterCausticsScale : packoffset(c298.y);
  float XfWaterCausticsFluctuation : packoffset(c298.z);
}

SamplerState XfWaterNormalMapSampler_s : register(s0);
SamplerState XfWaterCubeMapSampler_s : register(s1);
SamplerState XfWaterCausticsSampler_s : register(s2);
SamplerState XfWaterSceneBufferSampler_s : register(s3);
SamplerState XfWaterZBufferSampler_s : register(s4);
Texture2D<float4> XfWaterNormalMapTex : register(t0);
TextureCube<float4> XfWaterCubeMapTex : register(t1);
Texture2D<float4> XfWaterCausticsTex : register(t2);
Texture2D<float4> XfWaterSceneBufferTex : register(t3);
Texture2D<float4> XfWaterZBufferTex : register(t4);

struct Wave {
  float freq;  // 2*PI / wavelength
  float amp;   // amplitude
  float phase; // speed * 2*PI / wavelength
  float2 dir;
};

float evaluateWave(Wave w, float2 pos, float t) {
  return w.amp * sin(dot(w.dir, pos) * w.freq + t * w.phase);
}

float getFresnel(float3 normal, float3 eye) {
  float fresnel = pow(1.0f - dot(normal, eye), 5.0f);
  return fresnel * gXfFresnelFactor.x + gXfFresnelFactor.y;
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

  float3 refract_dir = normalize(refract(-E, -Nw, 1.0 / flexibility));
  float3 rot_e = mul(float4(-E, 0), gXfView).xyz;
  float3 rot_r = mul(float4(refract_dir, 0), gXfView).xyz;

  float2 fluctuation = (rot_r.xy - rot_e.xy) * XfWaterRefractionAmp * saturate(1000.0 / v7.w);
  float2 tex = (v7.xy / v7.w * XfWaterRefractionScale + fluctuation + gXfScreenOfs) * gXfScreenScale;

  // depth-based blend factor
  float r = 1.0 - XfWaterZBufferTex.Sample(XfWaterZBufferSampler_s, tex).x;
  float a = XfWaterTransparency.y / (XfWaterTransparency.x - XfWaterTransparency.y);
  float depth = -(a * XfWaterTransparency.x) / (a + r);
  float view_distance = max(-depth - v7.w, 0);

  // color under the water surface
  float4 refraction = XfWaterSceneBufferTex.Sample(XfWaterSceneBufferSampler_s, tex);
  float4 under_water;

  [branch] if (XfWaterFilterEnable) {
    // reconstruct water depth
    Wave wave[NWAVES] = {
      { 1.0, 1.0, 0.5, float2(-1, 0) },
      { 2.0, 0.5, 1.3, float2(-0.7, 0.7) }
    };

    wave[0].freq = XfWaterFreq * 0.01f;
    wave[0].amp = XfWaterAmp * 100.0f;
    wave[1].freq = XfWaterFreq * 2.0 * 0.01f;
    wave[1].amp = XfWaterAmp * 0.5 * 100.0f;
    float time = XfWaterTime;

    float2 vpos = v7.xy / v7.w * XfWaterRefractionScale + fluctuation;
    float4 wpos = mul(float4(vpos, r, 1), gXfViewProjI);
    wpos /= wpos.w;

    float water_y = gXfWorld[1][3];
    [loop] for (int i = 0; i < NWAVES; i++) {
      water_y += evaluateWave(wave[i], wpos.xz, time);
    }
    float depth = max(water_y - wpos.y, 0);
    // caustics
    [branch] if (XfWaterCausticsEnable) {
      refraction += caustics(wpos.xz, depth);
    }
    under_water = scattering(depth, view_distance, 0, refraction);
  } else {
    float4 waterColor = lerp(XfWaterDeepColor, XfWaterShallowColor, facing);
    float per = saturate(view_distance / XfWaterTransparency.z);
    under_water = lerp(refraction, waterColor, per);
  }

  float4 final = lerp(under_water * XfWaterAmount, XfWaterReflectionColor * reflection * XfWaterReflectionAmount, fresnel);

  // fog
  float fogfactor = 0.0f;
  [branch] if (gXfFogEnable) {
    float wDistEye = length(eyeVector.xyz);
    float blendFactor = 1.0; // gXfBlendFactor
    fogfactor = max(min((wDistEye - gXfFogFactor.x) * gXfFogFactor.z, gXfFogColor.a), 0) * blendFactor;
  }

  o0 = float4(lerp(final.rgb, gXfFogColor.rgb, fogfactor), 1);
}
