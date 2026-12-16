// Hue and chrominance restoration plus the UpgradeToneMap structure, ported from the Luma Framework (https://github.com/Filoppi/Luma-Framework):
// Jzazbz (Color/JzAzBz.hlsl), RestoreHueAndChrominance (Color/ColorGradingLUT.hlsl, BT.709 only, no lightness blend, no chroma clamp)
// and UpgradeToneMap (Tonemap/Tonemap.hlsl, from RenoDX by ShortFuse). Jzazbz takes linear rgb with a paper white of 100 nits at 1.
#ifndef SRC_TELLTALE_HUE_RESTORE_HLSLI_
#define SRC_TELLTALE_HUE_RESTORE_HLSLI_

#include "./luma.hlsli"

static const float Rec709_WhiteLevelNits = 100.0f;
static const float JZAZBZ_EXPONENT_SCALE_FACTOR = 1.7f;
static const float3 Rec709_Luminance = float3(0.2126f, 0.7152f, 0.0722f);

float3 Sign_Fast(float3 x) { return x >= 0.0 ? 1.0 : -1.0; }

float GetLuminanceBT709(float3 color) { return dot(color, Rec709_Luminance); }

// Mirrors negative values around zero before and after the encode
float3 Linear_to_PQ_Mirror(float3 linear_color, float exponent) {
  const float3 color_sign = Sign_Fast(linear_color);
  float3 color_pow = pow(abs(linear_color), PQ_constant_M1);
  float3 numerator = PQ_constant_C1 + PQ_constant_C2 * color_pow;
  float3 denominator = 1.f + PQ_constant_C3 * color_pow;
  return pow(numerator / denominator, PQ_constant_M2 * exponent) * color_sign;
}

float3 PQ_to_Linear_Mirror(float3 pq_color, float exponent) {
  const float3 color_sign = Sign_Fast(pq_color);
  float3 color_pow = pow(abs(pq_color), 1.f / (PQ_constant_M2 * exponent));
  float3 numerator = max(color_pow - PQ_constant_C1, 0.f);
  float3 denominator = PQ_constant_C2 - (PQ_constant_C3 * color_pow);
  return pow(numerator / denominator, 1.f / PQ_constant_M1) * color_sign;
}

float3 RGBToJzazbz(float3 rgb_bt709) {
  const float3 rgb = BT709_To_BT2020(rgb_bt709);
  float3 lms;
  lms.x = rgb[0] * 0.530004f + rgb[1] * 0.355704f + rgb[2] * 0.086090f;
  lms.y = rgb[0] * 0.289388f + rgb[1] * 0.525395f + rgb[2] * 0.157481f;
  lms.z = rgb[0] * 0.091098f + rgb[1] * 0.147588f + rgb[2] * 0.734234f;

  const float3 lms_pq = Linear_to_PQ_Mirror(lms / (HDR10_MaxWhiteNits / Rec709_WhiteLevelNits), JZAZBZ_EXPONENT_SCALE_FACTOR);

  const float iz = 0.5f * lms_pq.x + 0.5f * lms_pq.y;

  float3 jab;
  jab.x = (0.44f * iz) / (1.0f - 0.56f * iz) - 1.6295499532821566e-11f;
  jab.y = 3.524000f * lms_pq.x - 4.066708f * lms_pq.y + 0.542708f * lms_pq.z;
  jab.z = 0.199076f * lms_pq.x + 1.096799f * lms_pq.y - 1.295875f * lms_pq.z;
  return jab;
}

float3 JzazbzToRGB(float3 jab) {
  const float jz = jab[0] + 1.6295499532821566e-11f;
  const float iz = jz / (0.44f + 0.56f * jz);
  const float a = jab[1];
  const float b = jab[2];

  float3 lms;
  lms.x = iz + a * 1.386050432715393e-1f + b * 5.804731615611869e-2f;
  lms.y = iz + a * -1.386050432715393e-1f + b * -5.804731615611869e-2f;
  lms.z = iz + a * -9.601924202631895e-2f + b * -8.118918960560390e-1f;

  const float3 lms_lin = PQ_to_Linear_Mirror(lms, JZAZBZ_EXPONENT_SCALE_FACTOR) * (HDR10_MaxWhiteNits / Rec709_WhiteLevelNits);

  float3 rgb;
  rgb.x = lms_lin.x * 2.990669f + lms_lin.y * -2.049742f + lms_lin.z * 0.088977f;
  rgb.y = lms_lin.x * -1.634525f + lms_lin.y * 3.145627f + lms_lin.z * -0.483037f;
  rgb.z = lms_lin.x * -0.042505f + lms_lin.y * -0.377983f + lms_lin.z * 1.448019f;
  return BT2020_To_BT709(rgb);
}

float SafeDivision(float quotient, float dividend, float fallback) {
  return dividend == 0.f ? fallback : quotient / dividend;
}

// Restores the source color hue and chrominance through Jzazbz (works beyond SDR in brightness and gamut). Both colors are linear BT.709.
// The sweet spot for a strong hue restoration is 0.75, for chrominance up to 1.
float3 RestoreHueAndChrominance(float3 target_color, float3 source_color, float hue_strength, float chrominance_strength) {
  // Black or invalid colors fail the conversion
  if (GetLuminanceBT709(target_color) <= 1.175494351e-38f) return target_color;

  const float3 source_lab = RGBToJzazbz(source_color);
  float3 target_lab = RGBToJzazbz(target_color);
  const float current_chrominance = length(target_lab.yz);

  if (hue_strength != 0.f) {
    // Blend the ab coordinates (hue and chroma together), then bring the chroma back to the original one
    target_lab.yz = lerp(target_lab.yz, source_lab.yz, hue_strength);
    target_lab.yz *= SafeDivision(current_chrominance, length(target_lab.yz), 1.f);
  }

  if (chrominance_strength != 0.f) {
    const float chrominance_ratio = SafeDivision(length(source_lab.yz), current_chrominance, 1.f);
    target_lab.yz *= lerp(1.f, chrominance_ratio, chrominance_strength);
  }

  return JzazbzToRGB(target_lab);
}

// From RenoDX, by ShortFuse: carries the post process (graded vs neutral) luminance change over the untonemapped color
float3 UpgradeToneMap(float3 color_untonemapped, float3 color_tonemapped, float3 color_tonemapped_graded) {
  const float y_untonemapped = GetLuminanceBT709(color_untonemapped);
  const float y_tonemapped = GetLuminanceBT709(color_tonemapped);
  const float y_tonemapped_graded = GetLuminanceBT709(color_tonemapped_graded);

  float ratio;
  if (y_untonemapped < y_tonemapped) {
    ratio = y_untonemapped / y_tonemapped;
  } else {
    const float y_delta = max(0, y_untonemapped - y_tonemapped);  // Cleans up NaN
    const float y_new = y_tonemapped_graded + y_delta;
    ratio = (y_tonemapped_graded > 0) ? (y_new / y_tonemapped_graded) : 0;
  }

  // Match hue
  return RestoreHueAndChrominance(color_tonemapped_graded * ratio, color_tonemapped_graded, 1.0, 0.0);
}

#endif  // SRC_TELLTALE_HUE_RESTORE_HLSLI_
