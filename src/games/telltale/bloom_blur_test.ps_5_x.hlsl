// Dev test for patch_constants.hpp (gate G4): the bloom blur pixel shader 0x2E83510E, vanilla math from the decompiled dump, with
// the output green and blue scaled by peak_white_nits / 10000. Reads the settings buffer (b13), so the bloom turns red at the default
// peak and the tint follows the Peak Brightness setting. Substituted at shader creation only when [renodx-telltale-dev]
// PatchConstantsTest=1.
#include "./shared.h"

Texture2D<float4> t0 : register(t0);

SamplerState s0_s : register(s0);

void main(
  float2 v0 : TEXCOORD0,
  float2 w0 : TEXCOORD1,
  float2 v1 : TEXCOORD2,
  float2 w1 : TEXCOORD3,
  float2 v2 : TEXCOORD4,
  float4 v3 : SV_Position0,
  out float4 o0 : SV_Target0)
{
  float4 r0,r1;

  r0.xyzw = t0.Sample(s0_s, w0.xy).xyzw;
  r0.xyzw = float4(0.25,0.25,0.25,0.25) * r0.xyzw;
  r1.xyzw = t0.Sample(s0_s, v0.xy).xyzw;
  r0.xyzw = r1.xyzw * float4(0.0625,0.0625,0.0625,0.0625) + r0.xyzw;
  r1.xyzw = t0.Sample(s0_s, v1.xy).xyzw;
  r0.xyzw = r1.xyzw * float4(0.375,0.375,0.375,0.375) + r0.xyzw;
  r1.xyzw = t0.Sample(s0_s, w1.xy).xyzw;
  r0.xyzw = r1.xyzw * float4(0.25,0.25,0.25,0.25) + r0.xyzw;
  r1.xyzw = t0.Sample(s0_s, v2.xy).xyzw;
  o0.xyzw = r1.xyzw * float4(0.0625,0.0625,0.0625,0.0625) + r0.xyzw;

  // Test tint: green and blue follow peak_white_nits (1000 nits -> 0.1)
  o0.yz *= shader_injection.peak_white_nits / 10000.0;
}
