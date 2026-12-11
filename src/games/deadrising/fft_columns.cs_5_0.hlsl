// FFT convolution bloom, pass 2: per column, forward FFT along y, multiply by the cached kernel spectrum, inverse FFT along y.
// Rows outside the scene image are zero going in and are not written coming out (the inverse row pass only reads the image rows).
// The kernel spectrum is the raw FFT of the kernel, so it is divided by its DC term (= the kernel sum) here.

#include "./fft_common.hlsli"

Texture2D<float4> input_tex : register(t0);
Texture2D<float> kernel_spectrum_tex : register(t1);
RWTexture2D<float4> output_tex : register(u0);

cbuffer FftConstants : register(b0) {
  float4 buffer_rect;  // x, y, width, height of the scene image inside the working buffer, in texels
};

[numthreads(FFT_THREADS, 1, 1)]
void main(uint3 group_id: SV_GroupID, uint thread: SV_GroupIndex) {
  const uint column = group_id.x;
  const uint first_row = uint(buffer_rect.y);
  const uint end_row = first_row + uint(buffer_rect.w);

  [unroll] for (uint half_index = 0u; half_index < 2u; ++half_index) {
    const uint y = thread + half_index * FFT_THREADS;
    const bool inside = (y >= first_row && y < end_row);
    fft_data[0][y] = inside ? input_tex.Load(int3(column, y, 0)) : float4(0.f, 0.f, 0.f, 0.f);
  }
  GroupMemoryBarrierWithGroupSync();

  Fft1024(thread, -1.f);

  const float kernel_sum = kernel_spectrum_tex.Load(int3(0, 0, 0));
  [unroll] for (uint multiply_index = 0u; multiply_index < 2u; ++multiply_index) {
    const uint y = thread + multiply_index * FFT_THREADS;
    fft_data[0][y] *= kernel_spectrum_tex.Load(int3(column, y, 0)) / kernel_sum;
  }
  GroupMemoryBarrierWithGroupSync();

  Fft1024(thread, 1.f);

  [unroll] for (uint store_index = 0u; store_index < 2u; ++store_index) {
    const uint y = thread + store_index * FFT_THREADS;
    if (y >= first_row && y < end_row) {
      output_tex[uint2(column, y)] = fft_data[0][y] / float(FFT_SIZE);
    }
  }
}
