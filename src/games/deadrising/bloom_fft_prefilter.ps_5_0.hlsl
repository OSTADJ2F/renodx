// FFT convolution bloom input: Karis-averaged downsample of the scene (gamma 2.2 encoded) into linear light, written into the
// aspect-correct rectangle of the 1024x1024 working buffer (the viewport is that rectangle). A 13-tap pattern
// (2:1 downsample at equal sizes) with the tap spacing scaled by the source/destination size ratio. Output: (R, G, B, 0), the
// packed complex layout the FFT passes expect.

#include "./bloom_common.hlsli"

Texture2D<float4> scene_tex : register(t0);

cbuffer PrefilterConstants : register(b0) {
  float4 buffer_rect;  // x, y, width, height of the scene image inside the working buffer, in texels
  float4 scene_size;   // xy = scene size in texels
};

float3 SceneCorner(float2 corner, int2 max_texel) {
  const int2 base = int2(round(corner));
  const int2 a = clamp(base + int2(-1, -1), 0, max_texel);
  const int2 b = clamp(base + int2(0, -1), 0, max_texel);
  const int2 c = clamp(base + int2(-1, 0), 0, max_texel);
  const int2 d = clamp(base, 0, max_texel);
  const float3 sum = Gamma22Decode(scene_tex.Load(int3(a, 0)).rgb) + Gamma22Decode(scene_tex.Load(int3(b, 0)).rgb)
                     + Gamma22Decode(scene_tex.Load(int3(c, 0)).rgb) + Gamma22Decode(scene_tex.Load(int3(d, 0)).rgb);
  return min(max(sum * 0.25f, 0.f), 60000.f);
}

float KarisWeight(float3 color) {
  return 1.f / (1.f + dot(color, float3(0.2126f, 0.7152f, 0.0722f)));
}

float4 main(float4 vpos: SV_POSITION)
    : SV_TARGET {
  const int2 max_texel = int2(scene_size.xy) - 1;
  const float2 texels_per_pixel = scene_size.xy / buffer_rect.zw;
  // Center of the destination pixel in source corner coordinates, and the tap spacing (1 for a 2:1 downsample).
  const float2 center = (vpos.xy - buffer_rect.xy) * texels_per_pixel;
  const float2 tap_step = texels_per_pixel * 0.5f;

  const float3 a = SceneCorner(center + tap_step * float2(-2, -2), max_texel);
  const float3 b = SceneCorner(center + tap_step * float2(0, -2), max_texel);
  const float3 c = SceneCorner(center + tap_step * float2(2, -2), max_texel);
  const float3 d = SceneCorner(center + tap_step * float2(-2, 0), max_texel);
  const float3 e = SceneCorner(center, max_texel);
  const float3 f = SceneCorner(center + tap_step * float2(2, 0), max_texel);
  const float3 g = SceneCorner(center + tap_step * float2(-2, 2), max_texel);
  const float3 h = SceneCorner(center + tap_step * float2(0, 2), max_texel);
  const float3 i = SceneCorner(center + tap_step * float2(2, 2), max_texel);
  const float3 j = SceneCorner(center + tap_step * float2(-1, -1), max_texel);
  const float3 k = SceneCorner(center + tap_step * float2(1, -1), max_texel);
  const float3 l = SceneCorner(center + tap_step * float2(-1, 1), max_texel);
  const float3 m = SceneCorner(center + tap_step * float2(1, 1), max_texel);

  const float3 group_center = (j + k + l + m) * 0.25f;
  const float3 group0 = (a + b + d + e) * 0.25f;
  const float3 group1 = (b + c + e + f) * 0.25f;
  const float3 group2 = (d + e + g + h) * 0.25f;
  const float3 group3 = (e + f + h + i) * 0.25f;

  const float w_center = 0.5f * KarisWeight(group_center);
  const float w0 = 0.125f * KarisWeight(group0);
  const float w1 = 0.125f * KarisWeight(group1);
  const float w2 = 0.125f * KarisWeight(group2);
  const float w3 = 0.125f * KarisWeight(group3);

  const float3 result = (group_center * w_center + group0 * w0 + group1 * w1 + group2 * w2 + group3 * w3)
                        / (w_center + w0 + w1 + w2 + w3);
  return float4(result, 0.f);
}
