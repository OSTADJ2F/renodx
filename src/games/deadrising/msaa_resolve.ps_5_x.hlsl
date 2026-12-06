// HDR-aware MSAA resolve: samples are weighted by 1 / (1 + max channel) so bright
// subsamples do not dominate edge pixels (tonemap-before-resolve approximation).
Texture2DMS<float4> source : register(t0);

cbuffer resolve_constants : register(b0) {
  float sample_count;
};

float4 main(float4 vpos: SV_POSITION)
    : SV_TARGET {
  const int2 pixel = int2(vpos.xy);
  const uint count = (uint)sample_count;

  float3 weighted_sum = 0.f;
  float weight_sum = 0.f;
  float alpha_sum = 0.f;
  for (uint i = 0u; i < count; ++i) {
    const float4 color = source.Load(pixel, i);
    const float weight = 1.f / (1.f + max(max(max(color.r, color.g), color.b), 0.f));
    weighted_sum += color.rgb * weight;
    weight_sum += weight;
    alpha_sum += color.a;
  }

  return float4(weighted_sum / weight_sum, alpha_sum / sample_count);
}
