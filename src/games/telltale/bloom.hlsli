// Shared by the Telltale bloom passes (Batman 0x82CC606A / 0x2E83510E / 0xECA88FA4, The Walking Dead 0x0B62302E / 0x377DA97D).
// Bloom behaviour ported from Luma 1 (Luma-TWD and Luma-Batman bloom shaders, https://github.com/Filoppi/Luma-Framework), adapted to
// RenoDX settings. The mod's bloom runs in HDR only: SDR keeps the exact vanilla code of each shader.
#ifndef SRC_TELLTALE_BLOOM_HLSLI_
#define SRC_TELLTALE_BLOOM_HLSLI_

#include "./shared.h"

// Define BLOOM_HDR as a constant before including to compile one path only (offline vanilla check: /D BLOOM_HDR=false).
#ifndef BLOOM_HDR
#define BLOOM_HDR (shader_injection.display_mode == 1.f)
#endif

// Cubic B-spline filter in 4 bilinear fetches. The texel size is read from the texture.
float4 SampleBSpline4(Texture2D<float4> tex, SamplerState smp, float2 uv) {
  float2 src_size;
  tex.GetDimensions(src_size.x, src_size.y);
  const float2 inv_src_size = rcp(src_size);

  float2 coord_grid = uv * src_size - 0.5;
  float2 index = floor(coord_grid);
  float2 fraction = coord_grid - index;
  float2 one_frac = 1.0 - fraction;
  float2 one_frac2 = one_frac * one_frac;
  float2 fraction2 = fraction * fraction;
  float2 w0 = 1.0 / 6.0 * one_frac2 * one_frac;
  float2 w1 = 2.0 / 3.0 - 0.5 * fraction2 * (2.0 - fraction);
  float2 w2 = 2.0 / 3.0 - 0.5 * one_frac2 * (2.0 - one_frac);
  float2 w3 = 1.0 / 6.0 * fraction2 * fraction;
  float2 g0 = w0 + w1;
  float2 g1 = w2 + w3;
  float2 h0 = ((w1 / g0) - 0.5 + index) * inv_src_size;
  float2 h1 = ((w3 / g1) + 1.5 + index) * inv_src_size;

  float4 tex00 = tex.SampleLevel(smp, float2(h0.x, h0.y), 0.0);
  float4 tex10 = tex.SampleLevel(smp, float2(h1.x, h0.y), 0.0);
  float4 tex01 = tex.SampleLevel(smp, float2(h0.x, h1.y), 0.0);
  float4 tex11 = tex.SampleLevel(smp, float2(h1.x, h1.y), 0.0);

  tex00 = lerp(tex01, tex00, g0.y);
  tex10 = lerp(tex11, tex10, g0.y);
  return lerp(tex10, tex00, g0.x);
}

// The four bloom mips decoded as rgb * 2 * a (the HDR prefilter writes a = 0.5, so this returns the color) and summed.
// The B-spline filter runs on the encoded texels before the decode, the same order as vanilla's bilinear sampling.
float3 SampleBloomMips(
    Texture2D<float4> mip1, SamplerState sampler1,
    Texture2D<float4> mip2, SamplerState sampler2,
    Texture2D<float4> mip3, SamplerState sampler3,
    Texture2D<float4> mip4, SamplerState sampler4,
    float2 uv) {
  const float4 m2 = SampleBSpline4(mip2, sampler2, uv);
  const float4 m1 = SampleBSpline4(mip1, sampler1, uv);
  const float4 m3 = SampleBSpline4(mip3, sampler3, uv);
  const float4 m4 = SampleBSpline4(mip4, sampler4, uv);
  return m2.rgb * (m2.w + m2.w)
         + m1.rgb * (m1.w + m1.w)
         + m3.rgb * (m3.w + m3.w)
         + m4.rgb * (m4.w + m4.w);
}

#endif  // SRC_TELLTALE_BLOOM_HLSLI_
