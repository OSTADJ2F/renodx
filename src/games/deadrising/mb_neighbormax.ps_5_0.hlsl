// Motion blur neighbor max/min: 3x3 tile max (.xy) and min (.zw). Diagonal tiles only count for max when their velocity points toward the center tile (Jimenez).

#include "./mb_common.hlsli"

Texture2D<float4> tile_tex : register(t0);

float4 main(float4 vpos : SV_POSITION, float2 texcoord : TEXCOORD0) : SV_TARGET {
  uint width, height;
  tile_tex.GetDimensions(width, height);
  const int2 center = int2(vpos.xy);
  const int2 limit = int2(width, height) - 1;
  float2 best_max = float2(0, 0);
  float best_max_len = 0.f;
  float2 best_min = float2(0, 0);
  float best_min_len = 1e20f;
  [unroll] for (int y = -1; y <= 1; ++y) {
    [unroll] for (int x = -1; x <= 1; ++x) {
      const int2 offset = int2(x, y);
      const float4 t = tile_tex.Load(int3(clamp(center + offset, 0, limit), 0));
      const float l_min = LengthSquared(t.zw);
      if (l_min < best_min_len) {
        best_min_len = l_min;
        best_min = t.zw;
      }
      const float2 v = t.xy;
      const float l = LengthSquared(v);
      if (l <= best_max_len) continue;
      if (x != 0 && y != 0 && dot(v, -float2(offset)) <= 0.5f * sqrt(l) * 1.41421356f) continue;  // within 60 degrees of pointing at the center
      best_max_len = l;
      best_max = v;
    }
  }
  return float4(best_max, best_min);
}
