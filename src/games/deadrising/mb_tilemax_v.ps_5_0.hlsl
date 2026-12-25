// Motion blur tile max/min, vertical: longest (.xy) and shortest (.zw) velocity over K rows of the horizontal result (output ceil(W/K) x ceil(H/K)).

#include "./mb_common.hlsli"

Texture2D<float4> tile_h_tex : register(t0);

float4 main(float4 vpos : SV_POSITION, float2 texcoord : TEXCOORD0) : SV_TARGET {
  uint width, height;
  tile_h_tex.GetDimensions(width, height);
  const int k = (int)tile_params.x;
  const int2 origin = int2(int(vpos.x), int(vpos.y) * k);
  float2 best_max = float2(0, 0);
  float best_max_len = -1.f;
  float2 best_min = float2(0, 0);
  float best_min_len = 1e20f;
  [loop] for (int i = 0; i < k; ++i) {
    const int y = origin.y + i;
    if (y >= (int)height) break;
    const float4 t = tile_h_tex.Load(int3(origin.x, y, 0));
    const float l_max = LengthSquared(t.xy);
    if (l_max > best_max_len) {
      best_max_len = l_max;
      best_max = t.xy;
    }
    const float l_min = LengthSquared(t.zw);
    if (l_min < best_min_len) {
      best_min_len = l_min;
      best_min = t.zw;
    }
  }
  return float4(best_max, best_min);
}
