// Final motion vector texture: copies the main pass's MVs and replaces the "not written" sentinel (sky, anything drawn without a
// motion vector) with the camera motion reprojected from the scene depth, in the same convention as MvFromClip (prev_uv - cur_uv).
// The game's gXfViewProj holds the columns of the matrix in c0..c3, so clip = mul(row_major rows c0..c3, float4(position, 1)); the
// addon uploads that row-major matrix, its inverse and the previous frame's.

Texture2D<float2> motion_tex : register(t0);
Texture2D<float> depth_tex : register(t1);

cbuffer FillConstants : register(b0) {
  row_major float4x4 inverse_view_proj;
  row_major float4x4 previous_view_proj;
  float4 params;  // x: 1 writes zero everywhere (camera reset), yz: size in texels, w: 1 when depth_tex is the scene depth
};

static const float SENTINEL_THRESHOLD = 65000.f;

float2 main(float4 vpos: SV_POSITION)
    : SV_TARGET {
  if (params.x != 0.f) return float2(0, 0);

  const float2 motion = motion_tex.Load(int3(int2(vpos.xy), 0));
  if (abs(motion.x) < SENTINEL_THRESHOLD) return motion;
  if (params.w == 0.f) return float2(0, 0);

  const float depth = depth_tex.Load(int3(int2(vpos.xy), 0));
  const float2 uv = vpos.xy / params.yz;
  const float4 unprojected = mul(inverse_view_proj, float4(uv.x * 2.f - 1.f, 1.f - uv.y * 2.f, depth, 1.f));
  if (abs(unprojected.w) < 1e-20f) return float2(0, 0);

  const float4 previous_clip = mul(previous_view_proj, float4(unprojected.xyz / unprojected.w, 1.f));
  if (previous_clip.w <= 1e-6f) return float2(0, 0);
  const float2 previous_uv = previous_clip.xy / previous_clip.w * float2(0.5f, -0.5f) + 0.5f;
  const float2 result = previous_uv - uv;
  return (all(isfinite(result)) ? result : float2(0, 0));
}
