// Motion blur prep: splits the final motion vector into camera (depth reprojection, as mv_fill.ps_5_0.hlsl) and object parts,
// scales them by the shutter and strengths, outputs packed (velocity.x, velocity.y, length_px, scaled_linear_depth) in RGBA16F.

#include "./mb_common.hlsli"

Texture2D<float2> motion_tex : register(t0);
Texture2D<float> depth_tex : register(t1);

float4 main(float4 vpos : SV_POSITION, float2 texcoord : TEXCOORD0) : SV_TARGET {
  float linear_depth = 65000.f;

  const float depth = depth_tex.Load(int3(int2(vpos.xy * mv_params.w), 0));
  const float2 uv = vpos.xy * size.zw;
  const float4 ndc = float4(uv.x * 2.f - 1.f, 1.f - uv.y * 2.f, depth, 1.f);
  const float4 unprojected = mul(inverse_view_proj, ndc);
  if (abs(unprojected.w) > 1e-20f) {
    // Scale by 0.01 so Dead Rising's near=5..far=500000 range fits cleanly in FP16; SoftDepthCompare is scale-invariant.
    linear_depth = clamp((1.f / abs(unprojected.w)) * 0.01f, 0.f, 65000.f);
  }

  if (mv_params.y != 0.f) return float4(0.f, 0.f, 0.f, linear_depth);

  float2 camera = float2(0, 0);
  if (abs(unprojected.w) >= 1e-20f) {
    const float4 previous_clip = mul(previous_view_proj, float4(unprojected.xyz / unprojected.w, 1.f));
    if (previous_clip.w > 1e-6f) {
      camera = previous_clip.xy / previous_clip.w * float2(0.5f, -0.5f) + 0.5f - uv;
      if (!all(isfinite(camera))) camera = float2(0, 0);
    }
  }

  float2 object = float2(0, 0);
  if (blur_params.y > 0.f) {
    const float2 motion = motion_tex.Load(int3(int2(vpos.xy * mv_params.x), 0));
    if (all(isfinite(motion))) {
      object = motion - camera;
      // Suppress sub-pixel reprojection/FP16 mismatch so camera panning does not create fake object velocity across static geometry.
      const float object_px = length(object * size.xy);
      object *= smoothstep(0.35f, 0.85f, object_px);
    }
  }

  float2 velocity = (camera * blur_params.z + object * blur_params.y) * blur_params.x * size.xy * mv_params.z;
  float length_px = length(velocity);
  if (!all(isfinite(velocity)) || length_px < 0.5f) {
    return float4(0.f, 0.f, 0.f, linear_depth);
  }
  if (length_px > blur_params.w) {
    velocity *= blur_params.w / length_px;
    length_px = blur_params.w;
  }
  return float4(velocity, length_px, linear_depth);
}
