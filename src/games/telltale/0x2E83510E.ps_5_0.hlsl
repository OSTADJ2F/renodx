// Batman The Telltale Series - bloom blur 0x2E83510E (horizontal and vertical pass). Vanilla 1:1 baseline.
// Separable 5 tap blur, weights 1/16, 4/16, 6/16, 4/16, 1/16. Taps are the texcoords: v0.xy = -2 steps, v0.zw = -1 step,
// v1.xy = center, v1.zw = +1 step, v2.xy = +2 steps.
// Registered for Batman only (The Walking Dead keeps the game's blur, its prefilter and composite expect it). With HDR and Wide Blur on
// (bloom.hlsli) it is a 9 tap gaussian (sigma = 2 steps) at -4..+4 steps along the same per-tap step, weights exp(-x*x/8) normalized to
// sum 1, all 4 channels (alpha stays 0.5). Otherwise (SDR, or Wide Blur off) it runs the vanilla code below unchanged.

#include "./bloom.hlsli"

SamplerState s0 : register(s0);
Texture2D<float4> t0 : register(t0);

void main(
    float2 v0: TEXCOORD0,
    float2 v0zw: TEXCOORD1,
    float2 v1: TEXCOORD2,
    float2 v1zw: TEXCOORD3,
    float2 v2: TEXCOORD4,
    float4 v3: SV_Position0,
    out float4 o0: SV_Target0) {
  if (BLOOM_HDR && shader_injection.bloom_wide_blur != 0.f) {
    const float2 step_uv = v1zw - v1;

    // exp(-x*x/8) for x = 1..4 (x = 0 is exp(0) = 1), normalized over the 9 taps
    const float g1 = exp(-1.0 / 8.0);
    const float g2 = exp(-4.0 / 8.0);
    const float g3 = exp(-9.0 / 8.0);
    const float g4 = exp(-16.0 / 8.0);
    const float inv_sum = rcp(1.0 + 2.0 * (g1 + g2 + g3 + g4));

    float4 acc = t0.Sample(s0, v1) * inv_sum;
    acc += t0.Sample(s0, v1 + step_uv * 1.0) * (g1 * inv_sum);
    acc += t0.Sample(s0, v1 - step_uv * 1.0) * (g1 * inv_sum);
    acc += t0.Sample(s0, v1 + step_uv * 2.0) * (g2 * inv_sum);
    acc += t0.Sample(s0, v1 - step_uv * 2.0) * (g2 * inv_sum);
    acc += t0.Sample(s0, v1 + step_uv * 3.0) * (g3 * inv_sum);
    acc += t0.Sample(s0, v1 - step_uv * 3.0) * (g3 * inv_sum);
    acc += t0.Sample(s0, v1 + step_uv * 4.0) * (g4 * inv_sum);
    acc += t0.Sample(s0, v1 - step_uv * 4.0) * (g4 * inv_sum);
    o0 = acc;
  } else {
    float4 r0 = t0.Sample(s0, v0zw) * 0.25;
    float4 r1 = t0.Sample(s0, v0);
    r0 = r1 * 0.0625 + r0;
    r1 = t0.Sample(s0, v1);
    r0 = r1 * 0.375 + r0;
    r1 = t0.Sample(s0, v1zw);
    r0 = r1 * 0.25 + r0;
    r1 = t0.Sample(s0, v2);
    o0 = r1 * 0.0625 + r0;
  }
}
