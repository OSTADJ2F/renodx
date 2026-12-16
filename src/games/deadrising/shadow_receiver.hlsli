// XfMaterialShadowReceiver pixel shaders (system\xfshaderDx11\XfShadowReceiver.fx, XfMaterialShadow.fx),
// rewritten for the 0xHASH.ps_5_0.hlsl wrappers produced by deadrising/tools/gen_shadow_receiver.py.
//
// A wrapper defines the permutation (FUNC_SHADOW_ALBEDO_ALPHA, FUNC_SHADOW_CASTER, FUNC_SHADOW_MASK) and the
// SHADOW_REG_* registers of the resources the original binds, defines one SHADOW_PASS_* macro (which of the five
// ShadowReceiver passes becomes main) and includes this file. ShadowFiltering (CUSTOM_SHADOW_QUALITY): 0 = game, 1 = PCFSoft on every call, 2 = 6x6 taps -> 5x5 windows.
// Defining SHADOW_FILTER_GAME_ONLY (verification builds) compiles the game's filter calls unchanged.

#ifndef SRC_DEADRISING_SHADOW_RECEIVER_HLSLI_
#define SRC_DEADRISING_SHADOW_RECEIVER_HLSLI_

#include "./shared.h"
#include "./mv/mv_output.hlsli"

#define ALBEDO_ALPHA_DISABLE 0
#define ALBEDO_ALPHA_ENABLE  1

#define NOT_CASTER 0
#define CASTER     1

#define MASK_DISABLE   0
#define MASK_TEXCOORD1 1
#define MASK_TEXCOORD2 2

// $Globals (b0); offsets match the game's constant buffer.
cbuffer _Globals : register(b0) {
  float4 XfShadowColor : packoffset(c287);
  float XfShadowMaskPow : packoffset(c290);
  float4x4 XfShadowProjectionMatrix0 : packoffset(c291);
  float4x4 XfShadowProjectionMatrix1 : packoffset(c295);
  float4x4 XfShadowProjectionMatrix2 : packoffset(c299);
  float XfShadowSlopeDepthBias : packoffset(c303.z);
  float3 XfShadowLightDir : packoffset(c304);
  float3 XfShadowLightPos : packoffset(c305);
  float XfShadowPCFRadius : packoffset(c305.w);
  float3 XfShadowMapRange : packoffset(c306);
  float XfShadowTransparency : packoffset(c306.w);
  float4 XfShadowSpotLightParam : packoffset(c308);
  float XfShadowBorderGradation : packoffset(c309);
}

#ifdef SHADOW_REG_ALBEDO_TEX
Texture2D<float4> XfAlbedoMap : register(SHADOW_REG_ALBEDO_TEX);
SamplerState XfSamplerAlbedoMap : register(SHADOW_REG_ALBEDO_SAMPLER);
#endif
#ifdef SHADOW_REG_MASK_TEX
Texture2D<float4> XfShadowMap : register(SHADOW_REG_MASK_TEX);
SamplerState XfSamplerShadowMap : register(SHADOW_REG_MASK_SAMPLER);
#endif
#ifdef SHADOW_REG_NEAR_TEX
Texture2D<float4> XfShadowMapTexNear : register(SHADOW_REG_NEAR_TEX);
SamplerState XfSamplerShadowMapNear : register(SHADOW_REG_NEAR_SAMPLER);
#endif
#ifdef SHADOW_REG_MIDDLE_TEX
Texture2D<float4> XfShadowMapTexMiddle : register(SHADOW_REG_MIDDLE_TEX);
SamplerState XfSamplerShadowMapMiddle : register(SHADOW_REG_MIDDLE_SAMPLER);
#endif
#ifdef SHADOW_REG_FAR_TEX
Texture2D<float4> XfShadowMapTexFar : register(SHADOW_REG_FAR_TEX);
SamplerState XfSamplerShadowMapFar : register(SHADOW_REG_FAR_SAMPLER);
#endif

struct VS_OUTPUT_MAP {
  float4 position : SV_POSITION;
  float4 wPosition : TEXCOORD0;
  float3 wNormal : TEXCOORD1;
  float4 vPosition : TEXCOORD2;
#if (FUNC_SHADOW_ALBEDO_ALPHA == ALBEDO_ALPHA_ENABLE)
  float2 texCoord : TEXCOORD3;
#if (FUNC_SHADOW_MASK != MASK_DISABLE)
  float2 texCoordMask : TEXCOORD4;
#endif
#else
#if (FUNC_SHADOW_MASK != MASK_DISABLE)
  float2 texCoordMask : TEXCOORD3;
#endif
#endif
#ifndef SHADOW_FILTER_GAME_ONLY
  float4 mvCurClip : TEXCOORD14;
  float4 mvPrevClip : TEXCOORD15;
#endif
};

// Pixel output: the shadow color plus motion vectors (SV_Target1) from the VS TEXCOORD14/15 clip positions.
#ifdef SHADOW_FILTER_GAME_ONLY
#define PS_OUT float4
#define PS_OUT_SEMANTIC : SV_Target
#define SHADOW_RETURN(c) return (c)
#else
#define PS_OUT_SEMANTIC
struct PS_OUT {
  float4 color : SV_Target;
  float4 mv : SV_Target1;
};
#define SHADOW_RETURN(c)                                           \
  {                                                                \
    PS_OUT o;                                                      \
    o.color = (c);                                                 \
    o.mv = float4(MvFromClip(I.mvCurClip, I.mvPrevClip), 0, 0);    \
    return o;                                                      \
  }
#endif

// The game's filter: 3x3 point taps -> four 2x2 windows, blended bilinearly.
float PCF(Texture2D tex, SamplerState s, float3 center) {
  float3 dmap_depth0;
  float3 dmap_depth1;
  float3 dmap_depth2;

  dmap_depth0.x = tex.Sample(s, float2(center.x - 1.0 * XfShadowPCFRadius, center.y - 1.0 * XfShadowPCFRadius)).r;
  dmap_depth0.y = tex.Sample(s, float2(center.x + 0.0 * XfShadowPCFRadius, center.y - 1.0 * XfShadowPCFRadius)).r;
  dmap_depth0.z = tex.Sample(s, float2(center.x + 1.0 * XfShadowPCFRadius, center.y - 1.0 * XfShadowPCFRadius)).r;

  dmap_depth1.x = tex.Sample(s, float2(center.x - 1.0 * XfShadowPCFRadius, center.y + 0.0 * XfShadowPCFRadius)).r;
  dmap_depth1.y = tex.Sample(s, float2(center.x + 0.0 * XfShadowPCFRadius, center.y + 0.0 * XfShadowPCFRadius)).r;
  dmap_depth1.z = tex.Sample(s, float2(center.x + 1.0 * XfShadowPCFRadius, center.y + 0.0 * XfShadowPCFRadius)).r;

  dmap_depth2.x = tex.Sample(s, float2(center.x - 1.0 * XfShadowPCFRadius, center.y + 1.0 * XfShadowPCFRadius)).r;
  dmap_depth2.y = tex.Sample(s, float2(center.x + 0.0 * XfShadowPCFRadius, center.y + 1.0 * XfShadowPCFRadius)).r;
  dmap_depth2.z = tex.Sample(s, float2(center.x + 1.0 * XfShadowPCFRadius, center.y + 1.0 * XfShadowPCFRadius)).r;

  float4 percent = {0.25, 0.25, 0.25, 0.25};
  float4 occ0 = (float4(dmap_depth0.x, dmap_depth0.y, dmap_depth1.x, dmap_depth1.y) < center.z) ? 1 : 0;
  float4 occ1 = (float4(dmap_depth0.y, dmap_depth0.z, dmap_depth1.y, dmap_depth1.z) < center.z) ? 1 : 0;
  float4 occ2 = (float4(dmap_depth1.x, dmap_depth1.y, dmap_depth2.x, dmap_depth2.y) < center.z) ? 1 : 0;
  float4 occ3 = (float4(dmap_depth1.y, dmap_depth1.z, dmap_depth2.y, dmap_depth2.z) < center.z) ? 1 : 0;
  float alpha0 = dot(occ0, percent);
  float alpha1 = dot(occ1, percent);
  float alpha2 = dot(occ2, percent);
  float alpha3 = dot(occ3, percent);

  float2 tex_frac = frac(center.xy / XfShadowPCFRadius);

  return lerp(lerp(alpha0, alpha1, tex_frac.x), lerp(alpha2, alpha3, tex_frac.x), tex_frac.y);
}

// The game's PCFSoft: 4x4 point taps -> four 3x3 windows.
float PCFSoft(Texture2D tex, SamplerState s, float3 center) {
  float4 dmap_depth0;
  float4 dmap_depth1;
  float4 dmap_depth2;
  float4 dmap_depth3;

  dmap_depth0.x = tex.Sample(s, float2(center.x - 2.0 * XfShadowPCFRadius, center.y - 2.0 * XfShadowPCFRadius)).r;
  dmap_depth0.y = tex.Sample(s, float2(center.x - 1.0 * XfShadowPCFRadius, center.y - 2.0 * XfShadowPCFRadius)).r;
  dmap_depth0.z = tex.Sample(s, float2(center.x + 0.0 * XfShadowPCFRadius, center.y - 2.0 * XfShadowPCFRadius)).r;
  dmap_depth0.w = tex.Sample(s, float2(center.x + 1.0 * XfShadowPCFRadius, center.y - 2.0 * XfShadowPCFRadius)).r;

  dmap_depth1.x = tex.Sample(s, float2(center.x - 2.0 * XfShadowPCFRadius, center.y - 1.0 * XfShadowPCFRadius)).r;
  dmap_depth1.y = tex.Sample(s, float2(center.x - 1.0 * XfShadowPCFRadius, center.y - 1.0 * XfShadowPCFRadius)).r;
  dmap_depth1.z = tex.Sample(s, float2(center.x + 0.0 * XfShadowPCFRadius, center.y - 1.0 * XfShadowPCFRadius)).r;
  dmap_depth1.w = tex.Sample(s, float2(center.x + 1.0 * XfShadowPCFRadius, center.y - 1.0 * XfShadowPCFRadius)).r;

  dmap_depth2.x = tex.Sample(s, float2(center.x - 2.0 * XfShadowPCFRadius, center.y + 0.0 * XfShadowPCFRadius)).r;
  dmap_depth2.y = tex.Sample(s, float2(center.x - 1.0 * XfShadowPCFRadius, center.y + 0.0 * XfShadowPCFRadius)).r;
  dmap_depth2.z = tex.Sample(s, float2(center.x + 0.0 * XfShadowPCFRadius, center.y + 0.0 * XfShadowPCFRadius)).r;
  dmap_depth2.w = tex.Sample(s, float2(center.x + 1.0 * XfShadowPCFRadius, center.y + 0.0 * XfShadowPCFRadius)).r;

  dmap_depth3.x = tex.Sample(s, float2(center.x - 2.0 * XfShadowPCFRadius, center.y + 1.0 * XfShadowPCFRadius)).r;
  dmap_depth3.y = tex.Sample(s, float2(center.x - 1.0 * XfShadowPCFRadius, center.y + 1.0 * XfShadowPCFRadius)).r;
  dmap_depth3.z = tex.Sample(s, float2(center.x + 0.0 * XfShadowPCFRadius, center.y + 1.0 * XfShadowPCFRadius)).r;
  dmap_depth3.w = tex.Sample(s, float2(center.x + 1.0 * XfShadowPCFRadius, center.y + 1.0 * XfShadowPCFRadius)).r;

  float4 percent = {1.0 / 9.0, 1.0 / 9.0, 1.0 / 9.0, 1.0 / 9.0};
  float4 occ0 = (dmap_depth0 < center.z) ? 1 : 0;
  float4 occ1 = (dmap_depth1 < center.z) ? 1 : 0;
  float4 occ2 = (dmap_depth2 < center.z) ? 1 : 0;
  float4 occ3 = (dmap_depth3 < center.z) ? 1 : 0;
  float alpha0 = dot(occ0.xyz, percent.xyz) + dot(occ1.xyz, percent.xyz) + dot(occ2.xyz, percent.xyz);
  float alpha1 = dot(occ0.yzw, percent.xyz) + dot(occ1.yzw, percent.xyz) + dot(occ2.yzw, percent.xyz);
  float alpha2 = dot(occ1.xyz, percent.xyz) + dot(occ2.xyz, percent.xyz) + dot(occ3.xyz, percent.xyz);
  float alpha3 = dot(occ1.yzw, percent.xyz) + dot(occ2.yzw, percent.xyz) + dot(occ3.yzw, percent.xyz);

  float2 tex_frac = frac(center.xy / XfShadowPCFRadius);

  return lerp(lerp(alpha0, alpha1, tex_frac.x), lerp(alpha2, alpha3, tex_frac.x), tex_frac.y);
}

// PCFSoft pattern widened: 6x6 point taps (offsets -3..+2) -> four 5x5 windows, blended bilinearly.
float PCFSofter(Texture2D tex, SamplerState s, float3 center) {
  float occ[6][6];
  [unroll] for (int y = 0; y < 6; y++) {
    [unroll] for (int x = 0; x < 6; x++) {
      const float depth = tex.SampleLevel(s, float2(center.x + (x - 3) * XfShadowPCFRadius, center.y + (y - 3) * XfShadowPCFRadius), 0).r;
      occ[y][x] = (depth < center.z) ? 1 : 0;
    }
  }

  // Window columns 0 and 1 (x taps 0..4 and 1..5) per row, then rows 0..4 (top) and 1..5 (bottom).
  float2 alpha_top = 0;
  float2 alpha_bottom = 0;
  [unroll] for (int row = 0; row < 6; row++) {
    float2 row_sum = 0;
    [unroll] for (int tap = 0; tap < 5; tap++) {
      row_sum += float2(occ[row][tap], occ[row][tap + 1]);
    }
    if (row < 5) alpha_top += row_sum;
    if (row > 0) alpha_bottom += row_sum;
  }
  alpha_top /= 25.0;
  alpha_bottom /= 25.0;

  float2 tex_frac = frac(center.xy / XfShadowPCFRadius);

  return lerp(lerp(alpha_top.x, alpha_top.y, tex_frac.x), lerp(alpha_bottom.x, alpha_bottom.y, tex_frac.x), tex_frac.y);
}

// ShadowFiltering: the game's PCF calls become PCFSoft (Soft) or PCFSofter (Softer); the game's PCFSoft calls only
// change for Softer.
#ifdef SHADOW_FILTER_GAME_ONLY
#define ShadowFilterPCF     PCF
#define ShadowFilterPCFSoft PCFSoft
#else
float ShadowFilterPCF(Texture2D tex, SamplerState s, float3 center) {
  float alpha;
  if (CUSTOM_SHADOW_QUALITY == 2.f) {
    alpha = PCFSofter(tex, s, center);
  } else if (CUSTOM_SHADOW_QUALITY == 1.f) {
    alpha = PCFSoft(tex, s, center);
  } else {
    alpha = PCF(tex, s, center);
  }
  return alpha;
}

float ShadowFilterPCFSoft(Texture2D tex, SamplerState s, float3 center) {
  float alpha;
  if (CUSTOM_SHADOW_QUALITY == 2.f) {
    alpha = PCFSofter(tex, s, center);
  } else {
    alpha = PCFSoft(tex, s, center);
  }
  return alpha;
}
#endif

#ifdef SHADOW_PASS_LSM
PS_OUT main(VS_OUTPUT_MAP I) PS_OUT_SEMANTIC {
  float4 col;
  float dist = I.wPosition.w;
  if (dist < XfShadowMapRange.z) {
    float3 wn = normalize(I.wNormal);
#if (FUNC_SHADOW_CASTER == CASTER)
    float shade;
    shade = saturate(dot(wn, -XfShadowLightDir) * XfShadowBorderGradation);
#else
    if (dot(wn, XfShadowLightDir) < 0) {
#endif
    col = XfShadowColor;
#if (FUNC_SHADOW_ALBEDO_ALPHA == ALBEDO_ALPHA_ENABLE)
    float albedo_alpha = XfAlbedoMap.Sample(XfSamplerAlbedoMap, I.texCoord).a;
#endif
    float alpha = 1;

    float3 slope_biased_pos = I.wPosition.xyz - XfShadowLightDir * XfShadowSlopeDepthBias * dist / XfShadowMapRange.z;

    if (dist < XfShadowMapRange.x) {
      float4 pos0 = mul(float4(slope_biased_pos, 1), XfShadowProjectionMatrix0);
      pos0 /= pos0.w;
      alpha = ShadowFilterPCF(XfShadowMapTexNear, XfSamplerShadowMapNear, pos0.xyz);
    }
    if ((dist > XfShadowMapRange.x * 0.8f) && (dist < XfShadowMapRange.y)) {
      float4 pos1 = mul(float4(slope_biased_pos, 1), XfShadowProjectionMatrix1);
      pos1 /= pos1.w;
      float per = saturate((dist - XfShadowMapRange.x * 0.8f) * 5.0f / XfShadowMapRange.x);
      float a = ShadowFilterPCF(XfShadowMapTexMiddle, XfSamplerShadowMapMiddle, pos1.xyz);
      alpha = lerp(alpha, a, per);
    }
    if (dist > XfShadowMapRange.y * 0.8f) {
      float4 pos2 = mul(float4(slope_biased_pos, 1), XfShadowProjectionMatrix2);
      pos2 /= pos2.w;
      float per = saturate((dist - XfShadowMapRange.y * 0.8f) * 5.0f / XfShadowMapRange.y);
      float a = ShadowFilterPCF(XfShadowMapTexFar, XfSamplerShadowMapFar, pos2.xyz);
      alpha = lerp(alpha, a, per);
    }
    if (dist > XfShadowMapRange.z * 0.8f) {
      float per = saturate((dist - XfShadowMapRange.z * 0.8f) * 5.0f / XfShadowMapRange.z);
      alpha = lerp(alpha, 0, per);
    }
#if (FUNC_SHADOW_CASTER == CASTER)
    alpha = max(alpha, (1.0f - shade));
#endif
    alpha *= XfShadowTransparency;

#if (FUNC_SHADOW_ALBEDO_ALPHA == ALBEDO_ALPHA_ENABLE)
    alpha *= albedo_alpha;
#endif
    col.a *= alpha;
#if (FUNC_SHADOW_MASK != MASK_DISABLE)
    col.a *= pow(XfShadowMap.Sample(XfSamplerShadowMap, I.texCoordMask).r, XfShadowMaskPow);
#endif
#if (FUNC_SHADOW_CASTER == NOT_CASTER)
    } else {
      col = float4(0, 0, 0, 0);
    }
#endif
  } else {
    col = float4(0, 0, 0, 0);
  }

  SHADOW_RETURN(col);
}
#endif

#ifdef SHADOW_PASS_SOFT
PS_OUT main(VS_OUTPUT_MAP I) PS_OUT_SEMANTIC {
  float4 col;

  float3 wn = normalize(I.wNormal);
#if (FUNC_SHADOW_CASTER == CASTER)
  float shade;
  shade = saturate(dot(wn, -XfShadowLightDir) * XfShadowBorderGradation);
#else
  if (dot(wn, XfShadowLightDir) < 0) {
#endif

  col = XfShadowColor;
#if (FUNC_SHADOW_ALBEDO_ALPHA == ALBEDO_ALPHA_ENABLE)
  float albedo_alpha = XfAlbedoMap.Sample(XfSamplerAlbedoMap, I.texCoord).a;
#endif
  float alpha = 1;

  float4 pos = mul(float4(I.wPosition.xyz, 1), XfShadowProjectionMatrix0);
  pos /= pos.w;
  if (all(pos.xyz > 0) && all(pos.xyz < 1)) {
    alpha = ShadowFilterPCFSoft(XfShadowMapTexNear, XfSamplerShadowMapNear, pos.xyz);
#if (FUNC_SHADOW_CASTER == CASTER)
    alpha = max(alpha, (1.0f - shade));
#endif
  } else {
    alpha = 0;
  }

  alpha *= XfShadowTransparency;

#if (FUNC_SHADOW_ALBEDO_ALPHA == ALBEDO_ALPHA_ENABLE)
  alpha *= albedo_alpha;
#endif
  col.a *= alpha;
#if (FUNC_SHADOW_MASK != MASK_DISABLE)
  col.a *= pow(XfShadowMap.Sample(XfSamplerShadowMap, I.texCoordMask).r, XfShadowMaskPow);
#endif

#if (FUNC_SHADOW_CASTER == NOT_CASTER)
  } else {
    col = float4(0, 0, 0, 0);
  }
#endif

  SHADOW_RETURN(col);
}
#endif

#ifdef SHADOW_PASS_SPOT
PS_OUT main(VS_OUTPUT_MAP I) PS_OUT_SEMANTIC {
  float4 col;

  float3 wn = normalize(I.wNormal);
#if (FUNC_SHADOW_CASTER == CASTER)
  float shade;
  shade = saturate(dot(wn, -XfShadowLightDir) * XfShadowBorderGradation);
#else
  if (dot(wn, XfShadowLightDir) < 0) {
#endif

  col = XfShadowColor;
#if (FUNC_SHADOW_ALBEDO_ALPHA == ALBEDO_ALPHA_ENABLE)
  float albedo_alpha = XfAlbedoMap.Sample(XfSamplerAlbedoMap, I.texCoord).a;
#endif
  float alpha = 1;

  float4 pos = mul(float4(I.wPosition.xyz, 1), XfShadowProjectionMatrix0);
  pos /= pos.w;
  if (all(pos.xyz > 0) && all(pos.xyz < 1)) {
    alpha = ShadowFilterPCF(XfShadowMapTexNear, XfSamplerShadowMapNear, pos.xyz);
    float3 light_dir = normalize(I.wPosition.xyz - XfShadowLightPos);
#if (FUNC_SHADOW_CASTER == CASTER)
    alpha = max(alpha, (1.0f - shade));
#endif

    // cone-sread
    float cos_dir = dot(light_dir, XfShadowLightDir);
    alpha *= saturate((cos_dir - XfShadowSpotLightParam.y) / (XfShadowSpotLightParam.x - XfShadowSpotLightParam.y));

    // distance decay
    float light_dist = distance(I.wPosition.xyz, XfShadowLightPos);
    alpha *= max(1.0f - max(light_dist - XfShadowSpotLightParam.z, 0) / (XfShadowSpotLightParam.w - XfShadowSpotLightParam.z), 0);
  } else {
    alpha = 0;
  }

  alpha *= XfShadowTransparency;

#if (FUNC_SHADOW_ALBEDO_ALPHA == ALBEDO_ALPHA_ENABLE)
  alpha *= albedo_alpha;
#endif
  col.a *= alpha;
#if (FUNC_SHADOW_MASK != MASK_DISABLE)
  col.a *= pow(XfShadowMap.Sample(XfSamplerShadowMap, I.texCoordMask).r, XfShadowMaskPow);
#endif

#if (FUNC_SHADOW_CASTER == NOT_CASTER)
  } else {
    col = float4(0, 0, 0, 0);
  }
#endif

  SHADOW_RETURN(col);
}
#endif

#ifdef SHADOW_PASS_SPOT_SOFT
PS_OUT main(VS_OUTPUT_MAP I) PS_OUT_SEMANTIC {
  float4 col;
  float3 wn = normalize(I.wNormal);
#if (FUNC_SHADOW_CASTER == CASTER)
  float shade;
  shade = saturate(dot(wn, -XfShadowLightDir) * XfShadowBorderGradation);
#else
  if (dot(wn, XfShadowLightDir) < 0) {
#endif

  col = XfShadowColor;
#if (FUNC_SHADOW_ALBEDO_ALPHA == ALBEDO_ALPHA_ENABLE)
  float albedo_alpha = XfAlbedoMap.Sample(XfSamplerAlbedoMap, I.texCoord).a;
#endif
  float alpha = 1;

  float4 pos = mul(float4(I.wPosition.xyz, 1), XfShadowProjectionMatrix0);
  pos /= pos.w;
  if (all(pos.xyz > 0) && all(pos.xyz < 1)) {
    alpha = ShadowFilterPCFSoft(XfShadowMapTexNear, XfSamplerShadowMapNear, pos.xyz);
    float3 light_dir = normalize(I.wPosition.xyz - XfShadowLightPos);
#if (FUNC_SHADOW_CASTER == CASTER)
    alpha = max(alpha, (1.0f - shade));
#endif

    // cone-sread
    float cos_dir = dot(light_dir, XfShadowLightDir);
    alpha *= saturate((cos_dir - XfShadowSpotLightParam.y) / (XfShadowSpotLightParam.x - XfShadowSpotLightParam.y));

    // distance decay
    float light_dist = distance(I.wPosition.xyz, XfShadowLightPos);
    alpha *= max(1.0f - max(light_dist - XfShadowSpotLightParam.z, 0) / (XfShadowSpotLightParam.w - XfShadowSpotLightParam.z), 0);
  } else {
    alpha = 0;
  }

  alpha *= XfShadowTransparency;

#if (FUNC_SHADOW_ALBEDO_ALPHA == ALBEDO_ALPHA_ENABLE)
  alpha *= albedo_alpha;
#endif
  col.a *= alpha;
#if (FUNC_SHADOW_MASK != MASK_DISABLE)
  col.a *= pow(XfShadowMap.Sample(XfSamplerShadowMap, I.texCoordMask).r, XfShadowMaskPow);
#endif

#if (FUNC_SHADOW_CASTER == NOT_CASTER)
  } else {
    col = float4(0, 0, 0, 0);
  }
#endif

  SHADOW_RETURN(col);
}
#endif

#ifdef SHADOW_PASS_LSM_LIGHT
PS_OUT main(VS_OUTPUT_MAP I) PS_OUT_SEMANTIC {
  float4 col;
  float dist = I.wPosition.w;
  if (dist < XfShadowMapRange.z) {
    float3 wn = normalize(I.wNormal);
#if (FUNC_SHADOW_CASTER == CASTER)
    float shade;
    shade = saturate(dot(wn, -XfShadowLightDir) * XfShadowBorderGradation);
#else
    if (dot(wn, XfShadowLightDir) < 0) {
#endif
    float alpha = 1;
    col = XfShadowColor;
#if (FUNC_SHADOW_ALBEDO_ALPHA == ALBEDO_ALPHA_ENABLE)
    float albedo_alpha = XfAlbedoMap.Sample(XfSamplerAlbedoMap, I.texCoord).a;
#endif

    float3 slope_biased_pos = I.wPosition.xyz - XfShadowLightDir * XfShadowSlopeDepthBias * dist / XfShadowMapRange.z;

    if (dist < XfShadowMapRange.x) {
      float4 pos0 = mul(float4(slope_biased_pos, 1), XfShadowProjectionMatrix0);
      pos0 /= pos0.w;
      alpha = ShadowFilterPCF(XfShadowMapTexNear, XfSamplerShadowMapNear, pos0.xyz);
    }
    if (dist > XfShadowMapRange.x * 0.8f) {
      float per = 1.0f - saturate((dist - XfShadowMapRange.z * 0.8f) * 5.0f / XfShadowMapRange.z);
      alpha *= per;
    }
#if (FUNC_SHADOW_CASTER == CASTER)
    alpha = max(alpha, (1.0f - shade));
#endif
    alpha *= XfShadowTransparency;
#if (FUNC_SHADOW_ALBEDO_ALPHA == ALBEDO_ALPHA_ENABLE)
    alpha *= albedo_alpha;
#endif
    col.a *= alpha;
#if (FUNC_SHADOW_MASK != MASK_DISABLE)
    col.a *= pow(XfShadowMap.Sample(XfSamplerShadowMap, I.texCoordMask).r, XfShadowMaskPow);
#endif
#if (FUNC_SHADOW_CASTER == NOT_CASTER)
    } else {
      col = float4(0, 0, 0, 0);
    }
#endif
  } else {
    col = float4(0, 0, 0, 0);
  }

  SHADOW_RETURN(col);
}
#endif

#endif  // SRC_DEADRISING_SHADOW_RECEIVER_HLSLI_
