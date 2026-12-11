// Shared by the FFT convolution bloom compute passes. One thread group transforms one 1024-point line of the 1024x1024 working
// buffer. Each texel holds two complex numbers: (R + iG) in .xy and (B + 0i) in .zw. The kernel is real, so convolving the packed
// values convolves R, G and B independently and the real/imaginary parts come back as separate channels. Keep FFT_SIZE in sync
// with FFT_SIZE in bloom_fft.hpp.
#ifndef SRC_GAMES_DEADRISING_FFT_COMMON_HLSLI_
#define SRC_GAMES_DEADRISING_FFT_COMMON_HLSLI_

#define FFT_SIZE 1024u
#define FFT_STAGES 10u
#define FFT_THREADS 512u

static const float FFT_PI = 3.14159265358979f;

// Ping-pong buffers of the Stockham passes (2 x 16 KB = the 32 KB groupshared limit).
groupshared float4 fft_data[2][FFT_SIZE];

float2 ComplexMultiply(float2 a, float2 b) {
  return float2(a.x * b.x - a.y * b.y, a.x * b.y + a.y * b.x);
}

// Radix-2 Stockham FFT of fft_data[0] (natural order in and out, unnormalized). direction = -1 forward, +1 inverse.
// The caller fills fft_data[0] and syncs the group first; the result is in fft_data[0] and visible to the group on return.
void Fft1024(uint thread, float direction) {
  [unroll] for (uint stage = 0u; stage < FFT_STAGES; ++stage) {
    const uint span = 1u << stage;
    const uint twiddle_index = thread & (span - 1u);
    float2 twiddle;
    sincos(direction * FFT_PI * float(twiddle_index) / float(span), twiddle.y, twiddle.x);

    const uint source = stage & 1u;
    const float4 even = fft_data[source][thread];
    const float4 odd_raw = fft_data[source][thread + FFT_THREADS];
    const float4 odd = float4(ComplexMultiply(odd_raw.xy, twiddle), ComplexMultiply(odd_raw.zw, twiddle));

    const uint destination_index = ((thread - twiddle_index) << 1u) + twiddle_index;
    fft_data[source ^ 1u][destination_index] = even + odd;
    fft_data[source ^ 1u][destination_index + span] = even - odd;
    GroupMemoryBarrierWithGroupSync();
  }
}

#endif  // SRC_GAMES_DEADRISING_FFT_COMMON_HLSLI_
