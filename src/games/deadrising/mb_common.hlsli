// Per-object motion blur (Jimenez, "Next Generation Post Processing in Call of Duty: Advanced Warfare", SIGGRAPH 2014;
// McGuire et al. 2012 reconstruction filter; Guertin et al. 2014 sample direction alternation). Shared declarations.

#ifndef SRC_DEADRISING_MB_COMMON_HLSLI_
#define SRC_DEADRISING_MB_COMMON_HLSLI_

cbuffer MbConstants : register(b0) {
  row_major float4x4 inverse_view_proj;
  row_major float4x4 previous_view_proj;
  float4 size;         // W, H, 1/W, 1/H (output px)
  float4 mv_params;    // x: MV texel = output px * x (render-scale top-left rect), y: reset (1 = zero velocity), z: MV units to output px multiplier, w: depth texel = output px * w
  float4 blur_params;  // x: shutter 0..1, y: object strength, z: camera strength, w: max radius px
  float4 tile_params;  // x: tile size K px, y: samples per side, z: soft depth extent (relative), w: unused
};

SamplerState point_sampler : register(s0);
SamplerState linear_sampler : register(s1);

// Interleaved gradient noise (Jimenez), static.
float InterleavedGradientNoise(float2 position) {
  return frac(52.9829189f * frac(dot(position, float2(0.06711056f, 0.00583715f))));
}

float LengthSquared(float2 v) { return dot(v, v); }

#endif  // SRC_DEADRISING_MB_COMMON_HLSLI_
