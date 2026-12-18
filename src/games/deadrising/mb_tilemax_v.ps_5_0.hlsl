// Motion blur tile max, vertical: longest velocity over K rows of the horizontal result (output ceil(W/K) x ceil(H/K)).

#include "./mb_common.hlsli"

Texture2D<float2> velocity_tex : register(t0);

float2 main(float4 vpos : SV_POSITION, float2 texcoord : TEXCOORD0) : SV_TARGET {
  uint width, height;
  velocity_tex.GetDimensions(width, height);
  const int k = (int)tile_params.x;
  const int2 origin = int2(int(vpos.x), int(vpos.y) * k);
  float2 best = float2(0, 0);
  float best_length = 0.f;
  [loop] for (int i = 0; i < k; ++i) {
    const int y = origin.y + i;
    if (y >= (int)height) break;
    const float2 v = velocity_tex.Load(int3(origin.x, y, 0));
    const float l = LengthSquared(v);
    if (l > best_length) {
      best_length = l;
      best = v;
    }
  }
  return best;
}
