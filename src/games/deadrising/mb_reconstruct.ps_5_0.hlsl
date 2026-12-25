// Motion blur reconstruction (Jimenez 2014 / McGuire 2012): jittered tile lookup, uniform-tile fast path, mirrored sample pairs,
// soft depth compare, cone and cylinder weights, alternating sample direction between the tile max and the center velocity (Guertin 2014).
// Blur is centered: samples span +-0.5 * velocity. Accumulation uses fast gamma 2.0 (scene is gamma 2.2 encoded).

#include "./mb_common.hlsli"

Texture2D<float4> scene_tex : register(t0);
Texture2D<float4> velocity_depth_tex : register(t1);  // xy: velocity px, z: length px, w: scaled linear depth
Texture2D<float4> neighbor_tex : register(t2);        // xy: max velocity px, zw: min velocity px

float3 Decode(float3 c) { return c * abs(c); }
float3 Encode(float3 c) { return sign(c) * sqrt(abs(c)); }

// 1 when a is in front of b (smaller depth), fading out over a relative extent.
float SoftDepthCompare(float a, float b) { return saturate(1.f - (a - b) / (tile_params.z * min(a, b) + 1e-6f)); }
float Cone(float distance, float radius) { return saturate(1.f - distance / max(radius, 1e-3f)); }
float Cylinder(float distance, float radius) { return 1.f - smoothstep(0.95f * radius, 1.05f * radius, distance); }

float4 main(float4 vpos : SV_POSITION, float2 texcoord : TEXCOORD0) : SV_TARGET {
  const int2 pixel = int2(vpos.xy);
  const float4 center_raw = scene_tex.Load(int3(pixel, 0));

  uint tile_width, tile_height;
  neighbor_tex.GetDimensions(tile_width, tile_height);
  const float noise = InterleavedGradientNoise(vpos.xy);
  const float2 jitter = float2(noise, InterleavedGradientNoise(vpos.xy + 5.588238f)) - 0.5f;
  const int2 tile = clamp(int2(floor((vpos.xy + jitter * tile_params.x) / tile_params.x)), 0, int2(tile_width, tile_height) - 1);
  const float4 neighbor = neighbor_tex.Load(int3(tile, 0));
  const float2 velocity_max = neighbor.xy;
  const float max_len = length(velocity_max);
  if (max_len < 0.5f) return center_raw;

  const float4 center_vd = velocity_depth_tex.Load(int3(pixel, 0));
  const float2 velocity_center = center_vd.xy;
  const float length_center = center_vd.z;
  const float depth_center = center_vd.w;

  const int max_count = clamp((int)tile_params.y, 1, 32);
  // Adaptive tap count: 1 bilinear tap per pixel of blur radius (0.5 * max_len), capped at the quality setting.
  const int count = clamp((int)ceil(max_len * 0.5f), 2, max_count);

  // Uniform-tile fast path (Jimenez 2014): when the whole 3x3 tile neighborhood moves together (typical during camera pans),
  // skip velocity/depth taps and depth-weight math and sample the scene directly along the center velocity.
  if (LengthSquared(velocity_max - neighbor.zw) < 1.0f && LengthSquared(velocity_max - velocity_center) < 1.0f) {
    float3 sum = Decode(center_raw.rgb);
    const float inv_count = 0.5f / (float)count;
    [loop] for (int i = 0; i < count; ++i) {
      const float2 offset = velocity_center * (((float)i + noise) * inv_count);
      const float2 uv1 = (vpos.xy + offset) * size.zw;
      const float2 uv2 = (vpos.xy - offset) * size.zw;
      sum += Decode(scene_tex.SampleLevel(linear_sampler, uv1, 0).rgb);
      sum += Decode(scene_tex.SampleLevel(linear_sampler, uv2, 0).rgb);
    }
    return float4(Encode(sum / (1.f + 2.f * (float)count)), center_raw.a);
  }

  const float center_weight = (float)count / max(length_center, 1.f);
  float3 sum = Decode(center_raw.rgb) * center_weight;
  float weight_sum = center_weight;
  const float inv_count = 0.5f / (float)count;

  [loop] for (int i = 0; i < count; ++i) {
    const float2 direction = ((i & 1) != 0 && length_center >= 0.5f) ? velocity_center : velocity_max;
    const float t = ((float)i + noise) * inv_count;
    const float2 offset = direction * t;
    const float distance = ((i & 1) != 0 && length_center >= 0.5f ? length_center : max_len) * t;

    const float2 uv1 = (vpos.xy + offset) * size.zw;
    const float2 uv2 = (vpos.xy - offset) * size.zw;
    const float4 vd1 = velocity_depth_tex.SampleLevel(point_sampler, uv1, 0);
    const float4 vd2 = velocity_depth_tex.SampleLevel(point_sampler, uv2, 0);
    const float length1 = vd1.z;
    const float length2 = vd2.z;
    const float depth1 = vd1.w;
    const float depth2 = vd2.w;

    // Sample Y contributes when it is in front of the center and its blur reaches it, or when the center is in front of Y and
    // the center's own blur reaches Y; plus the shared cylinder term.
    float2 weights;
    weights.x = SoftDepthCompare(depth1, depth_center) * Cone(distance, 0.5f * length1) +
                SoftDepthCompare(depth_center, depth1) * Cone(distance, 0.5f * length_center) +
                2.f * Cylinder(distance, 0.5f * length1) * Cylinder(distance, 0.5f * length_center);
    weights.y = SoftDepthCompare(depth2, depth_center) * Cone(distance, 0.5f * length2) +
                SoftDepthCompare(depth_center, depth2) * Cone(distance, 0.5f * length_center) +
                2.f * Cylinder(distance, 0.5f * length2) * Cylinder(distance, 0.5f * length_center);

    // Mirror fix: a faster foreground sample on one side also smears over its (background) mirror sample.
    if (depth1 > depth2 && length2 > length1) weights.x = max(weights.x, weights.y);
    if (depth2 > depth1 && length1 > length2) weights.y = max(weights.y, weights.x);

    if (weights.x > 0.f) {
      sum += Decode(scene_tex.SampleLevel(linear_sampler, uv1, 0).rgb) * weights.x;
      weight_sum += weights.x;
    }
    if (weights.y > 0.f) {
      sum += Decode(scene_tex.SampleLevel(linear_sampler, uv2, 0).rgb) * weights.y;
      weight_sum += weights.y;
    }
  }

  return float4(Encode(sum / weight_sum), center_raw.a);
}
