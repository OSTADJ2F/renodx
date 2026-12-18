#include "./shared.h"

cbuffer _Globals : register(b0) {
  float2 fxaaPixelSize : packoffset(c132);
}

SamplerState FXAASampler_s : register(s0);
Texture2D<float4> XfFXAATex : register(t0);

#define FXAA_SEARCH_STEPS        8
#define FXAA_SEARCH_THRESHOLD    ( 1.0 / 4.0 )
#define FXAA_SUBPIX_CAP          ( 3.0 / 4.0 )
#define FXAA_SUBPIX_TRIM         ( 1.0 / 4.0 )
#define FXAA_SUBPIX_TRIM_SCALE   ( 1.0 / ( 1.0 - FXAA_SUBPIX_TRIM ) )

// Return the luma, the estimation of luminance from rgb inputs.
// This approximates luma using one FMA instruction,
// skipping normalization and tossing out blue.
float FxaaLuma(float3 rgb) {
  return rgb.y * ( 0.587 / 0.299 ) + rgb.x;
}

float3 FxaaPixelShader(float2 pos, SamplerState smpl, Texture2D<float4> tex, float2 rcpFrame) {
  // Early exit if local contrast below edge detect limit
  float3 rgbN = tex.SampleLevel(smpl, pos.xy, 0.0, int2(0, -1)).xyz;
  float3 rgbW = tex.SampleLevel(smpl, pos.xy, 0.0, int2(-1, 0)).xyz;
  float3 rgbM = tex.SampleLevel(smpl, pos.xy, 0.0, int2(0, 0)).xyz;
  float3 rgbE = tex.SampleLevel(smpl, pos.xy, 0.0, int2(1, 0)).xyz;
  float3 rgbS = tex.SampleLevel(smpl, pos.xy, 0.0, int2(0, 1)).xyz;
  float lumaN = FxaaLuma(rgbN);
  float lumaW = FxaaLuma(rgbW);
  float lumaM = FxaaLuma(rgbM);
  float lumaE = FxaaLuma(rgbE);
  float lumaS = FxaaLuma(rgbS);
  float rangeMin = min(lumaM, min(min(lumaN, lumaW), min(lumaS, lumaE)));
  float rangeMax = max(lumaM, max(max(lumaN, lumaW), max(lumaS, lumaE)));
  float range = rangeMax - rangeMin;
  float3 rgbL = rgbN + rgbW + rgbM + rgbE + rgbS;

  // Compute lowpass
  float lumaL = (lumaN + lumaW + lumaE + lumaS) * 0.25;
  float rangeL = abs(lumaL - lumaM);
  float blendL = 0.0;
  if (range != 0)
    blendL = max(0.0, (rangeL / range) - FXAA_SUBPIX_TRIM) * FXAA_SUBPIX_TRIM_SCALE;
  blendL = min(FXAA_SUBPIX_CAP, blendL);

  // Choose vertical or horizontal search
  float3 rgbNW = tex.SampleLevel(smpl, pos.xy, 0.0, int2(-1, -1)).xyz;
  float3 rgbNE = tex.SampleLevel(smpl, pos.xy, 0.0, int2(1, -1)).xyz;
  float3 rgbSW = tex.SampleLevel(smpl, pos.xy, 0.0, int2(-1, 1)).xyz;
  float3 rgbSE = tex.SampleLevel(smpl, pos.xy, 0.0, int2(1, 1)).xyz;
  rgbL += (rgbNW + rgbNE + rgbSW + rgbSE);
  rgbL *= 1.0 / 9.0;
  float lumaNW = FxaaLuma(rgbNW);
  float lumaNE = FxaaLuma(rgbNE);
  float lumaSW = FxaaLuma(rgbSW);
  float lumaSE = FxaaLuma(rgbSE);
  float edgeVert = abs((0.25 * lumaNW) + (-0.5 * lumaN) + (0.25 * lumaNE)) +
                   abs((0.50 * lumaW) + (-1.0 * lumaM) + (0.50 * lumaE)) +
                   abs((0.25 * lumaSW) + (-0.5 * lumaS) + (0.25 * lumaSE));
  float edgeHorz = abs((0.25 * lumaNW) + (-0.5 * lumaW) + (0.25 * lumaSW)) +
                   abs((0.50 * lumaN) + (-1.0 * lumaM) + (0.50 * lumaS)) +
                   abs((0.25 * lumaNE) + (-0.5 * lumaE) + (0.25 * lumaSE));
  bool horzSpan = edgeHorz >= edgeVert;
  float lengthSign = horzSpan ? -rcpFrame.y : -rcpFrame.x;
  if (!horzSpan) {
    lumaN = lumaW;
    lumaS = lumaE;
  }
  float gradientN = abs(lumaN - lumaM);
  float gradientS = abs(lumaS - lumaM);
  lumaN = (lumaN + lumaM) * 0.5;
  lumaS = (lumaS + lumaM) * 0.5;

  // Choose side of pixel where gradient is highest
  bool pairN = gradientN >= gradientS;
  if (!pairN) {
    lumaN = lumaS;
    gradientN = gradientS;
    lengthSign *= -1.0;
  }
  float2 posN;
  posN.x = pos.x + (horzSpan ? 0.0 : lengthSign * 0.5);
  posN.y = pos.y + (horzSpan ? lengthSign * 0.5 : 0.0);

  gradientN *= FXAA_SEARCH_THRESHOLD;

  float2 posP = posN;
  float2 offNP = horzSpan ? float2(rcpFrame.x, 0.0) : float2(0.0f, rcpFrame.y);
  float lumaEndN = lumaN;
  float lumaEndP = lumaN;
  bool doneN = false;
  bool doneP = false;
  posN += offNP * float2(-1.0, -1.0);
  posP += offNP * float2(1.0, 1.0);

  for (int i = 0; i < FXAA_SEARCH_STEPS; i++) {
    if (!doneN)
      lumaEndN = FxaaLuma(tex.SampleLevel(smpl, posN.xy, 0).xyz);
    if (!doneP)
      lumaEndP = FxaaLuma(tex.SampleLevel(smpl, posP.xy, 0).xyz);
    doneN = doneN || (abs(lumaEndN - lumaN) >= gradientN);
    doneP = doneP || (abs(lumaEndP - lumaN) >= gradientN);
    if (doneN && doneP)
      break;
    if (!doneN)
      posN -= offNP;
    if (!doneP)
      posP += offNP;
  }

  // Handle if center is on positive or negative side
  float dstN = horzSpan ? pos.x - posN.x : pos.y - posN.y;
  float dstP = horzSpan ? posP.x - pos.x : posP.y - pos.y;
  bool directionN = dstN < dstP;
  lumaEndN = directionN ? lumaEndN : lumaEndP;

  // Check if pixel is in section of span which gets no filtering
  if (((lumaM - lumaN) < 0.0) == ((lumaEndN - lumaN) < 0.0))
    lengthSign = 0.0;

  // Compute sub-pixel offset and filter span
  float spanLength = (dstP + dstN);
  dstN = directionN ? dstN : dstP;
  float subPixelOffset = (0.5 + (dstN * (-1.0 / spanLength))) * lengthSign;
  float2 posF = float2(pos.x + (horzSpan ? 0.0 : subPixelOffset), pos.y + (horzSpan ? subPixelOffset : 0.0));
  float3 rgbF = tex.SampleLevel(smpl, posF, 0).xyz;
  return lerp(rgbF, rgbL, blendL);
}

// Improved FXAA: edge-threshold early exit, 12-step end-of-edge search, subpixel blend.
// Luma is compressed above 1 so HDR input behaves like SDR for edge detection only.
static const float FXAAQ_EDGE_THRESHOLD = 0.125;
static const float FXAAQ_EDGE_THRESHOLD_MIN = 0.0625;
static const float FXAAQ_SUBPIX = 0.75;
static const float FXAAQ_STEPS[12] = {1.0, 1.0, 1.0, 1.0, 1.0, 1.5, 2.0, 2.0, 2.0, 2.0, 4.0, 8.0};

float FxaaQLuma(float3 rgb) {
  float l = dot(rgb, float3(0.2126, 0.7152, 0.0722));
  return l <= 1.0 ? l : 2.0 - 1.0 / l;
}

float3 FxaaQuality(float2 pos, SamplerState smpl, Texture2D<float4> tex, float2 rcpFrame) {
  float3 rgbM = tex.SampleLevel(smpl, pos, 0.0).xyz;
  float lumaM = FxaaQLuma(rgbM);
  float lumaN = FxaaQLuma(tex.SampleLevel(smpl, pos, 0.0, int2(0, -1)).xyz);
  float lumaS = FxaaQLuma(tex.SampleLevel(smpl, pos, 0.0, int2(0, 1)).xyz);
  float lumaW = FxaaQLuma(tex.SampleLevel(smpl, pos, 0.0, int2(-1, 0)).xyz);
  float lumaE = FxaaQLuma(tex.SampleLevel(smpl, pos, 0.0, int2(1, 0)).xyz);

  float rangeMax = max(max(lumaN, lumaS), max(max(lumaW, lumaE), lumaM));
  float rangeMin = min(min(lumaN, lumaS), min(min(lumaW, lumaE), lumaM));
  float range = rangeMax - rangeMin;
  if (range < max(FXAAQ_EDGE_THRESHOLD_MIN, rangeMax * FXAAQ_EDGE_THRESHOLD)) return rgbM;

  float lumaNW = FxaaQLuma(tex.SampleLevel(smpl, pos, 0.0, int2(-1, -1)).xyz);
  float lumaNE = FxaaQLuma(tex.SampleLevel(smpl, pos, 0.0, int2(1, -1)).xyz);
  float lumaSW = FxaaQLuma(tex.SampleLevel(smpl, pos, 0.0, int2(-1, 1)).xyz);
  float lumaSE = FxaaQLuma(tex.SampleLevel(smpl, pos, 0.0, int2(1, 1)).xyz);

  // Subpixel aliasing amount from the 3x3 lowpass
  float lowpass = (2.0 * (lumaN + lumaS + lumaW + lumaE) + lumaNW + lumaNE + lumaSW + lumaSE) * (1.0 / 12.0);
  float blendC = saturate(abs(lowpass - lumaM) / range);
  blendC = blendC * blendC * (3.0 - 2.0 * blendC);
  float subpixOffset = blendC * blendC * FXAAQ_SUBPIX;

  // Edge orientation
  float edgeHorz = abs(lumaNW + lumaNE - 2.0 * lumaN) + 2.0 * abs(lumaW + lumaE - 2.0 * lumaM) + abs(lumaSW + lumaSE - 2.0 * lumaS);
  float edgeVert = abs(lumaNW + lumaSW - 2.0 * lumaW) + 2.0 * abs(lumaN + lumaS - 2.0 * lumaM) + abs(lumaNE + lumaSE - 2.0 * lumaE);
  bool horzSpan = edgeHorz >= edgeVert;

  float lengthSign = horzSpan ? rcpFrame.y : rcpFrame.x;
  float luma1 = horzSpan ? lumaN : lumaW;
  float luma2 = horzSpan ? lumaS : lumaE;
  float gradient1 = luma1 - lumaM;
  float gradient2 = luma2 - lumaM;
  bool is1Steepest = abs(gradient1) >= abs(gradient2);
  float gradientScaled = 0.25 * max(abs(gradient1), abs(gradient2));
  float lumaLocalAvg;
  if (is1Steepest) {
    lengthSign = -lengthSign;
    lumaLocalAvg = 0.5 * (luma1 + lumaM);
  } else {
    lumaLocalAvg = 0.5 * (luma2 + lumaM);
  }

  float2 posB = pos;
  float2 offNP = horzSpan ? float2(rcpFrame.x, 0.0) : float2(0.0, rcpFrame.y);
  if (horzSpan) posB.y += lengthSign * 0.5;
  else posB.x += lengthSign * 0.5;

  float2 posN = posB - offNP * FXAAQ_STEPS[0];
  float2 posP = posB + offNP * FXAAQ_STEPS[0];
  float lumaEndN = 0.0;
  float lumaEndP = 0.0;
  bool doneN = false;
  bool doneP = false;
  [unroll]
  for (int i = 0; i < 12; i++) {
    if (!doneN) {
      lumaEndN = FxaaQLuma(tex.SampleLevel(smpl, posN, 0.0).xyz) - lumaLocalAvg;
      doneN = abs(lumaEndN) >= gradientScaled;
    }
    if (!doneP) {
      lumaEndP = FxaaQLuma(tex.SampleLevel(smpl, posP, 0.0).xyz) - lumaLocalAvg;
      doneP = abs(lumaEndP) >= gradientScaled;
    }
    if (doneN && doneP) break;
    if (i < 11) {
      if (!doneN) posN -= offNP * FXAAQ_STEPS[i + 1];
      if (!doneP) posP += offNP * FXAAQ_STEPS[i + 1];
    }
  }

  float dstN = horzSpan ? pos.x - posN.x : pos.y - posN.y;
  float dstP = horzSpan ? posP.x - pos.x : posP.y - pos.y;
  bool directionN = dstN < dstP;
  float dst = min(dstN, dstP);
  float spanLength = dstN + dstP;
  bool centerSmaller = lumaM < lumaLocalAvg;
  bool endSmaller = (directionN ? lumaEndN : lumaEndP) < 0.0;
  float pixelOffset = (endSmaller != centerSmaller) ? (0.5 - dst / spanLength) : 0.0;
  float finalOffset = max(pixelOffset, subpixOffset);

  float2 posF = pos;
  if (horzSpan) posF.y += finalOffset * lengthSign;
  else posF.x += finalOffset * lengthSign;
  return tex.SampleLevel(smpl, posF, 0.0).xyz;
}

void main(
    float4 v0: SV_POSITION0,
    float4 v1: COLOR0,
    float2 v2: TEXCOORD0,
    float2 w2: TEXCOORD1,
    out float4 o0: SV_Target0) {
  if (CUSTOM_FXAA_SKIP != 0.f) {
    // An upscaler is working: the pass still has to write its render target, so copy the input through unchanged.
    o0 = float4(XfFXAATex.SampleLevel(FXAASampler_s, v2, 0.0).xyz, 1.0f);
  } else if (CUSTOM_FXAA_MODE == 0.f) {
    o0 = float4(FxaaPixelShader(v2, FXAASampler_s, XfFXAATex, fxaaPixelSize), 1.0f);
  } else {
    o0 = float4(FxaaQuality(v2, FXAASampler_s, XfFXAATex, fxaaPixelSize), 1.0f);
  }
}
