// FFT convolution bloom, pass 3: inverse FFT along x of the rows that hold the scene image. Output (R, G, B, ~0) is the
// convolved image in linear light (1/N of the 2D normalization is applied here, the other 1/N in the column pass).

#include "./fft_common.hlsli"

Texture2D<float4> input_tex : register(t0);
RWTexture2D<float4> output_tex : register(u0);

cbuffer FftConstants : register(b0) {
  float4 buffer_rect;  // x, y, width, height of the scene image inside the working buffer, in texels
};

[numthreads(FFT_THREADS, 1, 1)]
void main(uint3 group_id: SV_GroupID, uint thread: SV_GroupIndex) {
  const uint row = uint(buffer_rect.y) + group_id.x;

  [unroll] for (uint half_index = 0u; half_index < 2u; ++half_index) {
    const uint x = thread + half_index * FFT_THREADS;
    fft_data[0][x] = input_tex.Load(int3(x, row, 0));
  }
  GroupMemoryBarrierWithGroupSync();

  Fft1024(thread, 1.f);

  [unroll] for (uint store_index = 0u; store_index < 2u; ++store_index) {
    const uint x = thread + store_index * FFT_THREADS;
    output_tex[uint2(x, row)] = fft_data[0][x] / float(FFT_SIZE);
  }
}
