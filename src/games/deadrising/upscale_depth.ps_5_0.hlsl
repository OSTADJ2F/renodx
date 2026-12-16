// Placeholder upscale of the r32_float device depth: nearest texel from the top-left render-size rectangle of a screen-size copy.

Texture2D<float> source : register(t0);

cbuffer UpscaleConstants : register(b0) {
  float4 params;  // xy: screen size in texels, zw: render size in texels
};

float main(float4 vpos: SV_POSITION)
    : SV_TARGET {
  const int2 texel = min(int2(vpos.xy * (params.zw / params.xy)), int2(params.zw) - 1);
  return source.Load(int3(texel, 0));
}
