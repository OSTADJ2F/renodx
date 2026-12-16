// Output math ported from the Luma Framework (https://github.com/Filoppi/Luma-Framework), Luma 2 branch.
// Copyright (c) 2024+ Filippo Tarpini and Izueh. All rights reserved.
// Functions are copied as they are: CInfinityRollOff (Tonemap/CInfinityRolloff.hlsl), the colour space matrices, sRGB and gamma helpers,
// Linear_to_PQ, NRand3 and ApplyDithering (Color/Color.hlsl, Core/Math.hlsl, Core/Common.hlsl).
#ifndef SRC_TELLTALE_LUMA_HLSLI_
#define SRC_TELLTALE_LUMA_HLSLI_

static const float HDR10_MaxWhiteNits = 10000.0f;
static const float sRGB_WhiteLevelNits = 80.0f;
static const float DefaultGamma = 2.2f;

static const float PQ_constant_M1 = 0.1593017578125f;
static const float PQ_constant_M2 = 78.84375f;
static const float PQ_constant_C1 = 0.8359375f;
static const float PQ_constant_C2 = 18.8515625f;
static const float PQ_constant_C3 = 18.6875f;

static const float3x3 BT709_2_BT2020 = {
    0.627403914928436279296875f, 0.3292830288410186767578125f, 0.0433130674064159393310546875f,
    0.069097287952899932861328125f, 0.9195404052734375f, 0.011362315155565738677978515625f,
    0.01639143936336040496826171875f, 0.08801330626010894775390625f, 0.895595252513885498046875f};

static const float3x3 BT2020_2_BT709 = {
    1.66049098968505859375f, -0.58764111995697021484375f, -0.072849862277507781982421875f,
    -0.12455047667026519775390625f, 1.13289988040924072265625f, -0.0083494223654270172119140625f,
    -0.01815076358616352081298828125f, -0.100578896701335906982421875f, 1.11872971057891845703125f};

float3 BT709_To_BT2020(float3 color) {
  return mul(BT709_2_BT2020, color);
}

float3 BT2020_To_BT709(float3 color) {
  return mul(BT2020_2_BT709, color);
}

float max3(float3 _a) { return max(_a.x, max(_a.y, _a.z)); }

/// Piecewise rolloff: identity below anchor, asymptotic to peak above it.
/// Requires anchor < peak and compression_strength >= 1.
#define C_INFINITY_ROLLOFF_GENERATOR(T)                                                       \
  T CInfinityRollOff(T color, T peak, T anchor, float compression_strength) {                 \
    T shoulder_range = peak - anchor;                                                         \
    T distance_from_anchor = max(color - anchor, (T)0.f);                                     \
    T inverse_position = shoulder_range * rcp(compression_strength * distance_from_anchor);   \
    T flat_weight = exp2(-inverse_position);                                                  \
    T response_denominator = mad(compression_strength, inverse_position, flat_weight);        \
    return mad(shoulder_range, rcp(response_denominator), color - distance_from_anchor);      \
  }

C_INFINITY_ROLLOFF_GENERATOR(float)
C_INFINITY_ROLLOFF_GENERATOR(float3)

#undef C_INFINITY_ROLLOFF_GENERATOR

/// Compresses the largest absolute channel toward peak while preserving RGB ratios.
float3 CInfinityRollOffMaxChannel(float3 color, float peak, float anchor, float compression_strength) {
  float max_channel = max3(abs(color));
  float new_max = CInfinityRollOff(max_channel, peak, anchor, compression_strength);
  return color * (max_channel != 0.f ? new_max / max_channel : 1.f);
}

float linear_to_sRGB_gamma1(float channel) {
  if (channel <= 0.0031308f) {
    channel = channel * 12.92f;
  } else {
    channel = 1.055f * pow(channel, 1.f / 2.4f) - 0.055f;
  }
  return channel;
}

float3 linear_to_sRGB_gamma(float3 color) {
  return float3(linear_to_sRGB_gamma1(color.r), linear_to_sRGB_gamma1(color.g), linear_to_sRGB_gamma1(color.b));
}

float3 gamma_to_linear(float3 color) {
  return pow(color, DefaultGamma);
}

float3 Linear_to_PQ_Positive(float3 linear_color) {
  linear_color = max(linear_color, 0.f);
  float3 color_pow = pow(linear_color, PQ_constant_M1);
  float3 numerator = PQ_constant_C1 + PQ_constant_C2 * color_pow;
  float3 denominator = 1.f + PQ_constant_C3 * color_pow;
  return pow(numerator / denominator, PQ_constant_M2);
}

// Returns a random value betweed 0 and 1
float3 NRand3(float2 seed, float tr = 1.0) {
  return frac(sin(dot(seed.xy, float2(34.483, 89.637) * tr)) * float3(29156.4765, 38273.5639, 47843.7546));
}

// "color" is already encoded (gamma space) with a paper white of 1
void ApplyDithering(inout float3 color, float2 uv, uint bit_depth, float time) {
  float dither_ratio = round(pow(2, bit_depth) - 1.0);
  const float tr = frac(time / 1337.7331) + 0.5;
  // Triangular distribution: more uniform noise by avoiding low-noise areas
  float3 rnd_value = NRand3(uv, tr) + NRand3(uv + 0.5789, tr) - 1.0;
  color += rnd_value / dither_ratio;
}

#endif  // SRC_TELLTALE_LUMA_HLSLI_
