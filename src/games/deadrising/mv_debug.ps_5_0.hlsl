// Motion vector debug view, drawn over the final image in the game's own (gamma encoded) output encoding.
// Vectors: r/g = signed uv motion (0.01 uv is full scale, 0.5 is still), b = length (0.01 uv is full).
// Magnitude: grey, 2 pixels of motion is white.

Texture2D<float2> motion_tex : register(t0);

cbuffer DebugConstants : register(b0) {
  float4 params;  // x: 1 vectors, 2 magnitude; yz: motion texture size in texels
};

float4 main(float4 vpos: SV_POSITION)
    : SV_TARGET {
  float2 motion = motion_tex.Load(int3(int2(vpos.xy), 0));
  if (!all(isfinite(motion))) motion = float2(0.f, 0.f);
  if (params.x == 1.f) {
    return float4(saturate(0.5f + 0.5f * motion / 0.01f), saturate(length(motion) / 0.01f), 1.f);
  }
  const float grey = saturate(length(motion * params.yz) / 2.f);
  return float4(grey, grey, grey, 1.f);
}
