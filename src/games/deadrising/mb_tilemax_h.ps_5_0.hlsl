// Motion blur tile max/min, horizontal: longest (.xy) and shortest (.zw) velocity over K texels of each row (output width ceil(W/K)).

#include "./mb_common.hlsli"

Texture2D<float4> velocity_depth_tex : register(t0);

float4 main(float4 vpos : SV_POSITION, float2 texcoord : TEXCOORD0) : SV_TARGET {
  uint width, height;
  velocity_depth_tex.GetDimensions(width, height);
  const int k = (int)tile_params.x;
  const int2 origin = int2(int(vpos.x) * k, int(vpos.y));
  float2 best_max = float2(0, 0);
  float best_max_len = -1.f;
  float2 best_min = float2(0, 0);
  float best_min_len = 1e20f;
  [loop] for (int i = 0; i < k; ++i) {
    const int x = origin.x + i;
    if (x >= (int)width) break;
    const float4 vd = velocity_depth_tex.Load(int3(x, origin.y, 0));
    const float l = vd.z;
    if (l > best_max_len) {
      best_max_len = l;
      best_max = vd.xy;
    }
    if (l < best_min_len) {
      best_min_len = l;
      best_min = vd.xy;
    }
  }
  return float4(best_max, best_min);
}
