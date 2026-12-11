// Shared by the FFT bloom passes and the bloom composite: sign-safe gamma 2.2 conversion. The scene before the levels pass is
// encoded with gamma 2.2 and can hold values above 1.
#ifndef SRC_GAMES_DEADRISING_BLOOM_COMMON_HLSLI_
#define SRC_GAMES_DEADRISING_BLOOM_COMMON_HLSLI_

float3 Gamma22Decode(float3 encoded) {
  return sign(encoded) * pow(abs(encoded), 2.2f);
}

float3 Gamma22Encode(float3 linear_color) {
  return sign(linear_color) * pow(abs(linear_color), 1.f / 2.2f);
}

#endif  // SRC_GAMES_DEADRISING_BLOOM_COMMON_HLSLI_
