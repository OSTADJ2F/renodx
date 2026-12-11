// FFT convolution bloom kernel setup, pass 1 (runs only when Bloom Radius changes): generates the point spread function
// procedurally, one row per thread group, with its origin at texel (0, 0) (negative offsets wrap) so its spectrum is real, and
// takes the forward FFT along x. The kernel is radially symmetric: a narrow Gaussian core plus a long power-law glare tail,
//   tail(r) ~ 1 / (1 + (r / r0)^2)^p,
// each normalized analytically; the final unit-energy normalization is the division by the spectrum's DC term at use.

#include "./fft_common.hlsli"

RWTexture2D<float4> output_tex : register(u0);

cbuffer KernelConstants : register(b0) {
  float4 kernel_params;  // x = tail scale r0 (texels), y = tail exponent p (> 1), z = core sigma (texels), w = glare fraction
};

// Hook for lens effects that depend on direction (diffraction spikes, ...): multiplies the radial profile. 1 = none.
float AngularModulation(float angle, float radius) {
  return 1.f;
}

float KernelValue(int2 offset) {
  const float2 position = float2(offset);
  const float radius_squared = dot(position, position);
  const float r0 = kernel_params.x;
  const float tail_exponent = kernel_params.y;
  const float core_sigma = kernel_params.z;

  const float core = exp(-0.5f * radius_squared / (core_sigma * core_sigma)) / (2.f * FFT_PI * core_sigma * core_sigma);
  const float tail = (tail_exponent - 1.f) / (FFT_PI * r0 * r0) * pow(1.f + radius_squared / (r0 * r0), -tail_exponent);
  const float radial = lerp(core, tail, kernel_params.w);
  return radial * AngularModulation(atan2(position.y, position.x), sqrt(radius_squared));
}

[numthreads(FFT_THREADS, 1, 1)]
void main(uint3 group_id: SV_GroupID, uint thread: SV_GroupIndex) {
  const uint row = group_id.x;
  const int wrapped_y = (row < FFT_SIZE / 2u) ? int(row) : int(row) - int(FFT_SIZE);

  [unroll] for (uint half_index = 0u; half_index < 2u; ++half_index) {
    const uint x = thread + half_index * FFT_THREADS;
    const int wrapped_x = (x < FFT_SIZE / 2u) ? int(x) : int(x) - int(FFT_SIZE);
    const float value = KernelValue(int2(wrapped_x, wrapped_y));
    fft_data[0][x] = float4(value, 0.f, value, 0.f);
  }
  GroupMemoryBarrierWithGroupSync();

  Fft1024(thread, -1.f);

  [unroll] for (uint store_index = 0u; store_index < 2u; ++store_index) {
    const uint x = thread + store_index * FFT_THREADS;
    output_tex[uint2(x, row)] = fft_data[0][x];
  }
}
