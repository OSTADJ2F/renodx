#include "./shared.h"

cbuffer _Globals : register(b0) {
  float3 gXfShiftHSV : packoffset(c131) = {0, 0, 0};
}

SamplerState PointSampler0_s : register(s0);
Texture2D<float4> XfPointTex0 : register(t0);

// Returns (hue in [0,1), saturation, value).
float3 RGBtoHSV(float3 rgb) {
  float maxC = max(max(rgb.g, rgb.b), rgb.r);
  float minC = min(min(rgb.g, rgb.b), rgb.r);
  float range = maxC - minC;

  float saturation = maxC != 0 ? range / maxC : 0;
  float hue = 0;
  if (saturation != 0) {
    if (rgb.r == maxC) {
      hue = (rgb.g - rgb.b) / range;
    } else if (rgb.g == maxC) {
      hue = 2 + (rgb.b - rgb.r) / range;
    } else {
      hue = 4 + (rgb.r - rgb.g) / range;
    }
    hue = hue / 6;
    if (hue < 0) {
      hue = 1 + hue;
    }
  }
  return float3(hue, saturation, maxC);
}

float3 HSVtoRGB(float3 hsv) {
  float h = 6 * hsv.x;
  float sector = floor(h);
  float f = h - sector;
  float s = hsv.y;
  float v = hsv.z;
  float p = v * (1 - s);
  float q = v * (1 - s * f);
  float t = v * (1 - s * (1 - f));

  if (sector < 1) {
    return float3(v, t, p);
  } else if (sector < 2) {
    return float3(q, v, p);
  } else if (sector < 3) {
    return float3(p, v, t);
  } else if (sector < 4) {
    return float3(p, q, v);
  } else if (sector < 5) {
    return float3(t, p, v);
  }
  return float3(v, p, q);
}

void main(
    float4 v0: SV_POSITION0,
    float4 v1: COLOR0,
    float2 v2: TEXCOORD0,
    out float4 o0: SV_Target0) {
  float4 color = XfPointTex0.Sample(PointSampler0_s, v2.xy);
  // HDR: value (max channel) is not clipped at 1; hue/saturation math is unchanged.
  float value_max = RENODX_TONE_MAP_TYPE != 0 ? renodx::math::FLT_MAX : 1.f;
  float3 rgb = min(value_max, max(0, color.rgb));

  float3 hsv = gXfShiftHSV + RGBtoHSV(rgb);
  if (hsv.x >= 1) {
    hsv.x = hsv.x - 1;
  }
  hsv.y = min(1, max(0, hsv.y));
  hsv.z = min(value_max, max(0, hsv.z));

  o0.rgb = HSVtoRGB(hsv);
  o0.a = color.a;
}
