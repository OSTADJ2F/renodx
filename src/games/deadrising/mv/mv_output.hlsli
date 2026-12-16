// Motion vector output for the main-pass pixel shaders: screen-space (uv) motion from the clip positions the VS passes
// in TEXCOORD14 (current) and TEXCOORD15 (previous) when MV_OUTPUT is defined (see mv/VS_SET.md).

#ifndef SRC_DEADRISING_MV_OUTPUT_HLSLI_
#define SRC_DEADRISING_MV_OUTPUT_HLSLI_

// prev_uv - cur_uv; (0, 0) when either clip position is behind the camera plane (w <= 1e-6).
float2 MvFromClip(float4 cur, float4 prev) {
  if (cur.w <= 1e-6f || prev.w <= 1e-6f) return float2(0, 0);
  float2 cur_uv = cur.xy / cur.w * float2(0.5f, -0.5f) + 0.5f;
  float2 prev_uv = prev.xy / prev.w * float2(0.5f, -0.5f) + 0.5f;
  return prev_uv - cur_uv;
}

#endif  // SRC_DEADRISING_MV_OUTPUT_HLSLI_
