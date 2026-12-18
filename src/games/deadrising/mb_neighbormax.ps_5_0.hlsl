// Motion blur neighbor max: 3x3 tile max. Diagonal tiles only count when their velocity points toward the center tile (Jimenez).

#include "./mb_common.hlsli"

Texture2D<float2> tile_tex : register(t0);

float2 main(float4 vpos : SV_POSITION, float2 texcoord : TEXCOORD0) : SV_TARGET {
  uint width, height;
  tile_tex.GetDimensions(width, height);
  const int2 center = int2(vpos.xy);
  const int2 limit = int2(width, height) - 1;
  float2 best = float2(0, 0);
  float best_length = 0.f;
  [unroll] for (int y = -1; y <= 1; ++y) {
    [unroll] for (int x = -1; x <= 1; ++x) {
      const int2 offset = int2(x, y);
      const float2 v = tile_tex.Load(int3(clamp(center + offset, 0, limit), 0));
      const float l = LengthSquared(v);
      if (l <= best_length) continue;
      if (x != 0 && y != 0 && dot(v, -float2(offset)) <= 0.5f * sqrt(l) * 1.41421356f) continue;  // within 60 degrees of pointing at the center
      best_length = l;
      best = v;
    }
  }
  return best;
}
