// Motion blur tile max, horizontal: longest velocity over K texels of each row (output width ceil(W/K)).

#include "./mb_common.hlsli"

Texture2D<float2> velocity_tex : register(t0);

float2 main(float4 vpos : SV_POSITION, float2 texcoord : TEXCOORD0) : SV_TARGET {
  uint width, height;
  velocity_tex.GetDimensions(width, height);
  const int k = (int)tile_params.x;
  const int2 origin = int2(int(vpos.x) * k, int(vpos.y));
  float2 best = float2(0, 0);
  float best_length = 0.f;
  [loop] for (int i = 0; i < k; ++i) {
    const int x = origin.x + i;
    if (x >= (int)width) break;
    const float2 v = velocity_tex.Load(int3(x, origin.y, 0));
    const float l = LengthSquared(v);
    if (l > best_length) {
      best_length = l;
      best = v;
    }
  }
  return best;
}
