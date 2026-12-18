// Motion blur reconstruction (Jimenez 2014 / McGuire 2012): jittered tile lookup, mirrored sample pairs, soft depth compare,
// cone and cylinder weights, alternating sample direction between the tile max and the center velocity (Guertin 2014).
// Blur is centered: samples span +-0.5 * velocity. Accumulation is in linear light, the scene is gamma 2.2 encoded.

#include "./mb_common.hlsli"

Texture2D<float4> scene_tex : register(t0);
Texture2D<float2> velocity_tex : register(t1);
Texture2D<float> depth_tex : register(t2);
Texture2D<float2> neighbor_tex : register(t3);

static const float GAMMA = 2.2f;

float3 Decode(float3 c) { return sign(c) * pow(abs(c), GAMMA); }
float3 Encode(float3 c) { return sign(c) * pow(abs(c), 1.f / GAMMA); }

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
  const float2 velocity_max = neighbor_tex.Load(int3(tile, 0));
  if (length(velocity_max) < 0.5f) return center_raw;

  const float2 velocity_center = velocity_tex.Load(int3(pixel, 0));
  const float depth_center = depth_tex.Load(int3(pixel, 0));
  const float length_center = length(velocity_center);
  const int count = clamp((int)tile_params.y, 1, 32);

  const float center_weight = (float)count / max(length_center, 1.f);
  float3 sum = Decode(center_raw.rgb) * center_weight;
  float weight_sum = center_weight;

  [loop] for (int i = 0; i < count; ++i) {
    const float2 direction = ((i & 1) != 0 && length_center >= 0.5f) ? velocity_center : velocity_max;
    const float2 offset = direction * ((((float)i + noise) / (float)count) * 0.5f);
    const float distance = length(offset);

    const float2 uv1 = (vpos.xy + offset) * size.zw;
    const float2 uv2 = (vpos.xy - offset) * size.zw;
    const float2 velocity1 = velocity_tex.SampleLevel(point_sampler, uv1, 0);
    const float2 velocity2 = velocity_tex.SampleLevel(point_sampler, uv2, 0);
    const float depth1 = depth_tex.SampleLevel(point_sampler, uv1, 0);
    const float depth2 = depth_tex.SampleLevel(point_sampler, uv2, 0);
    const float length1 = length(velocity1);
    const float length2 = length(velocity2);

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

    sum += Decode(scene_tex.SampleLevel(linear_sampler, uv1, 0).rgb) * weights.x;
    sum += Decode(scene_tex.SampleLevel(linear_sampler, uv2, 0).rgb) * weights.y;
    weight_sum += weights.x + weights.y;
  }

  return float4(Encode(sum / weight_sum), center_raw.a);
}
