#include "./shared.h"

SamplerState PointSampler0_s : register(s0);
SamplerState LinearSampler1_s : register(s1);
Texture2D<float4> XfPointTex0 : register(t0);
Texture2D<float4> XfLinearTex1 : register(t1);

void main(
    float4 v0: SV_POSITION0,
    float2 v1: TEXCOORD0,
    out float4 o0: SV_Target0) {
  if (CUSTOM_MOTION_BLUR_ACTIVE != 0.f) {  // mod motion blur replaces the game's: pass the scene through
    o0 = XfPointTex0.Sample(PointSampler0_s, v1);
    return;
  }
  float4 linearSample = XfLinearTex1.Sample(LinearSampler1_s, v1.xy).zxyw;
  float2 velocity = linearSample.yz + float2(-0.5, -0.5);
  float depthKey = linearSample.x;
  float threshold = 4.99999987e-5 + depthKey;

  float4 center = XfPointTex0.Sample(PointSampler0_s, v1.xy);

  float4 sum = float4(0, 0, 0, 0);
  float count = 0;
  if (threshold < center.w) {
    sum = center;
    count = 1 + count;
  }

  for (float i = 1; i < 8; i = i + 1) {
    float t = i / 7;
    float2 sampleUV = t * velocity + v1.xy;
    float4 tap = XfPointTex0.Sample(PointSampler0_s, sampleUV);
    if (threshold < tap.w) {
      sum = tap + sum;
      count = 1 + count;
    }
  }

  float4 result = center;
  if (0 < count) {
    result = sum / count;
  }
  o0 = result;
}
