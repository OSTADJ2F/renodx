// Placeholder upscale: stretches the top-left render-size rectangle of the scene color back to the full target (bilinear).
// The source is a screen-size copy of the target; only its top-left R rectangle holds the scene.

Texture2D<float4> source : register(t0);

cbuffer UpscaleConstants : register(b0) {
  float4 params;  // xy: screen size in texels, zw: render size in texels
};

float4 main(float4 vpos: SV_POSITION)
    : SV_TARGET {
  // Continuous source position in texels (texel centers at i + 0.5), clamped so the taps stay inside the R rectangle.
  const float2 position = clamp(vpos.xy * (params.zw / params.xy), 0.5f, params.zw - 0.5f) - 0.5f;
  const float2 base = floor(position);
  const float2 weight = position - base;
  const int2 first = int2(base);
  const int2 last = int2(params.zw) - 1;
  const int2 second = min(first + 1, last);
  const float4 top = lerp(source.Load(int3(first, 0)), source.Load(int3(second.x, first.y, 0)), weight.x);
  const float4 bottom = lerp(source.Load(int3(first.x, second.y, 0)), source.Load(int3(second, 0)), weight.x);
  return lerp(top, bottom, weight.y);
}
