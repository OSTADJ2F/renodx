// Motion blur prep: splits the final motion vector into camera (depth reprojection, as mv_fill.ps_5_0.hlsl) and object parts,
// scales them by the shutter and strengths, outputs velocity in output px and linear depth.

#include "./mb_common.hlsli"

Texture2D<float2> motion_tex : register(t0);
Texture2D<float> depth_tex : register(t1);

struct PrepOutput {
  float2 velocity : SV_TARGET0;
  float linear_depth : SV_TARGET1;
};

PrepOutput main(float4 vpos : SV_POSITION, float2 texcoord : TEXCOORD0) {
  PrepOutput output;
  output.velocity = float2(0, 0);
  output.linear_depth = 1e6f;

  const float depth = depth_tex.Load(int3(int2(vpos.xy * mv_params.w), 0));
  const float2 uv = vpos.xy * size.zw;
  const float4 ndc = float4(uv.x * 2.f - 1.f, 1.f - uv.y * 2.f, depth, 1.f);
  const float4 unprojected = mul(inverse_view_proj, ndc);
  if (abs(unprojected.w) > 1e-20f) output.linear_depth = 1.f / abs(unprojected.w);

  if (mv_params.y != 0.f) return output;

  const float2 motion = motion_tex.Load(int3(int2(vpos.xy * mv_params.x), 0));

  float2 camera = float2(0, 0);
  if (abs(unprojected.w) >= 1e-20f) {
    const float4 previous_clip = mul(previous_view_proj, float4(unprojected.xyz / unprojected.w, 1.f));
    if (previous_clip.w > 1e-6f) {
      camera = previous_clip.xy / previous_clip.w * float2(0.5f, -0.5f) + 0.5f - uv;
      if (!all(isfinite(camera))) camera = float2(0, 0);
    }
  }
  const float2 object = all(isfinite(motion)) ? motion - camera : float2(0, 0);

  float2 velocity = (camera * blur_params.z + object * blur_params.y) * blur_params.x * size.xy * mv_params.z;
  const float length_px = length(velocity);
  if (length_px > blur_params.w) velocity *= blur_params.w / length_px;
  output.velocity = all(isfinite(velocity)) ? velocity : float2(0, 0);
  return output;
}
