// Batman The Telltale Series - bloom prefilter 0x82CC606A. Vanilla 1:1 baseline.
// Writes RGBM: rgb = color * 0.5 / M, a = M, where M is the max channel quantized to 8 bits.
// HDR (bloom.hlsli): writes plain linear color with a constant a = 0.5 (the composite's rgb * 2 * a decode returns the color exactly) from a
// 13 tap Karis weighted downsample. bloom_hdr_range limits each tap: 0 = vanilla clamp, 0..1 soft shoulder, 1 = uncapped.
// HDR also boosts the glow mask (t1) taps by Emissive Boost (emissive.hlsli) before the range limit.
// SDR runs the vanilla code below unchanged.

#include "./bloom.hlsli"
#include "./emissive.hlsli"

cbuffer cb0 : register(b0) {
  float4 cb0[7];
}

cbuffer cb1 : register(b1) {
  float4 cb1[10];
}

SamplerState s0 : register(s0);
SamplerState s1 : register(s1);
Texture2D<float4> t0 : register(t0);
Texture2D<float4> t1 : register(t1);

// One HDR bloom tap: emissive boost, range limit, then the vanilla weighting.
float3 BloomTap(float2 uv, float range) {
  float3 scene = t0.SampleLevel(s0, uv, 0).xyz;
  const float raw_mask = t1.SampleLevel(s1, uv, 0).x;
  scene = ApplyEmissiveBoost(scene, raw_mask);
  if (range <= 0.0) {
    scene = min(scene, 1.0);
  } else if (range < 1.0) {
    const float m = max(scene.x, max(scene.y, scene.z));
    if (m > 1.0) {
      const float shoulder = range / (1.0 - range);
      const float m2 = 1.0 + (m - 1.0) / (1.0 + (m - 1.0) / shoulder);
      scene *= m2 / m;
    }
  }
  scene *= cb0[6].z;

  const float mask = raw_mask * cb0[6].z;
  const float avg = dot(scene, float3(0.333333, 0.333333, 0.333333));
  const float w = max(mask, saturate(avg - cb1[9].z) * cb1[9].w);
  return scene * w;
}

void main(
    float2 v0: TEXCOORD0,
    float4 v1: SV_Position0,
    out float4 o0: SV_Target0) {
  if (BLOOM_HDR) {
    uint tex_width, tex_height;
    t0.GetDimensions(tex_width, tex_height);
    const float2 texel = 1.0 / float2(tex_width, tex_height);
    const float range = saturate(shader_injection.bloom_hdr_range);

    // 13 tap downsample: inner group (+-1,+-1) weight 0.5; four outer groups (corner, two edges, center) weight 0.125 each
    const float3 center = BloomTap(v0, range);
    const float3 g_inner = (BloomTap(v0 + float2(-1.0, -1.0) * texel, range) + BloomTap(v0 + float2(1.0, -1.0) * texel, range)
                            + BloomTap(v0 + float2(-1.0, 1.0) * texel, range) + BloomTap(v0 + float2(1.0, 1.0) * texel, range)) * 0.25;
    const float3 g_tl = (BloomTap(v0 + float2(-2.0, -2.0) * texel, range) + BloomTap(v0 + float2(-2.0, 0.0) * texel, range)
                         + BloomTap(v0 + float2(0.0, -2.0) * texel, range) + center) * 0.25;
    const float3 g_tr = (BloomTap(v0 + float2(2.0, -2.0) * texel, range) + BloomTap(v0 + float2(2.0, 0.0) * texel, range)
                         + BloomTap(v0 + float2(0.0, -2.0) * texel, range) + center) * 0.25;
    const float3 g_bl = (BloomTap(v0 + float2(-2.0, 2.0) * texel, range) + BloomTap(v0 + float2(-2.0, 0.0) * texel, range)
                         + BloomTap(v0 + float2(0.0, 2.0) * texel, range) + center) * 0.25;
    const float3 g_br = (BloomTap(v0 + float2(2.0, 2.0) * texel, range) + BloomTap(v0 + float2(2.0, 0.0) * texel, range)
                         + BloomTap(v0 + float2(0.0, 2.0) * texel, range) + center) * 0.25;

    // Karis average: each group is weighted by 1 / (1 + luma), so single bright taps cannot dominate
    const float3 luma_weights = float3(0.2126, 0.7152, 0.0722);
    const float k_inner = 0.5 / (1.0 + dot(g_inner, luma_weights));
    const float k_tl = 0.125 / (1.0 + dot(g_tl, luma_weights));
    const float k_tr = 0.125 / (1.0 + dot(g_tr, luma_weights));
    const float k_bl = 0.125 / (1.0 + dot(g_bl, luma_weights));
    const float k_br = 0.125 / (1.0 + dot(g_br, luma_weights));
    float3 bloom = (g_inner * k_inner + g_tl * k_tl + g_tr * k_tr + g_bl * k_bl + g_br * k_br)
                   / (k_inner + k_tl + k_tr + k_bl + k_br);

    // Vanilla's RGBM encode maxed out at 2, so with no HDR range the result is clamped to 2
    if (range <= 0.0) {
      bloom = min(bloom, 2.0);
    }

    o0.rgb = bloom;
    o0.a = 0.5;
  } else {
    float mask = t1.Sample(s1, v0.xy).x * cb0[6].z;
    float3 scene = t0.Sample(s0, v0.xy).xyz * cb0[6].z;
    float avg = dot(scene, float3(0.333333, 0.333333, 0.333333));
    float w = max(mask, saturate(avg - cb1[9].z) * cb1[9].w);
    float3 color = (scene * w) * 0.5;
    float m = max(color.x, max(color.y, max(color.z, 0.000001)));
    float M = ceil(min(m, 1.0) * 255.0) * 0.003922;
    o0.xyz = color / M;
    o0.w = M;
  }
}
