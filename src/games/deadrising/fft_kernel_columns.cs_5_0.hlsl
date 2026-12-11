// FFT convolution bloom kernel setup, pass 2: forward FFT along y of the row-transformed kernel. The kernel is real and even,
// so its spectrum is real; the real part is stored as the cached kernel spectrum (R32F).

#include "./fft_common.hlsli"

Texture2D<float4> input_tex : register(t0);
RWTexture2D<float> output_tex : register(u0);

[numthreads(FFT_THREADS, 1, 1)]
void main(uint3 group_id: SV_GroupID, uint thread: SV_GroupIndex) {
  const uint column = group_id.x;

  [unroll] for (uint half_index = 0u; half_index < 2u; ++half_index) {
    const uint y = thread + half_index * FFT_THREADS;
    fft_data[0][y] = input_tex.Load(int3(column, y, 0));
  }
  GroupMemoryBarrierWithGroupSync();

  Fft1024(thread, -1.f);

  [unroll] for (uint store_index = 0u; store_index < 2u; ++store_index) {
    const uint y = thread + store_index * FFT_THREADS;
    output_tex[uint2(column, y)] = fft_data[0][y].x;
  }
}
