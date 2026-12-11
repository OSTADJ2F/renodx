// FFT convolution bloom, pass 1: forward FFT along x of the rows that hold the scene image (the other rows are zero and are
// skipped; the column pass treats them as zero). Texels left and right of the image are zero padding.

#include "./fft_common.hlsli"

Texture2D<float4> input_tex : register(t0);
RWTexture2D<float4> output_tex : register(u0);

cbuffer FftConstants : register(b0) {
  float4 buffer_rect;  // x, y, width, height of the scene image inside the working buffer, in texels
};

[numthreads(FFT_THREADS, 1, 1)]
void main(uint3 group_id: SV_GroupID, uint thread: SV_GroupIndex) {
  const uint row = uint(buffer_rect.y) + group_id.x;
  const uint first_column = uint(buffer_rect.x);
  const uint end_column = first_column + uint(buffer_rect.z);

  [unroll] for (uint half_index = 0u; half_index < 2u; ++half_index) {
    const uint x = thread + half_index * FFT_THREADS;
    const bool inside = (x >= first_column && x < end_column);
    fft_data[0][x] = inside ? input_tex.Load(int3(x, row, 0)) : float4(0.f, 0.f, 0.f, 0.f);
  }
  GroupMemoryBarrierWithGroupSync();

  Fft1024(thread, -1.f);

  [unroll] for (uint store_index = 0u; store_index < 2u; ++store_index) {
    const uint x = thread + store_index * FFT_THREADS;
    output_tex[uint2(x, row)] = fft_data[0][x];
  }
}
