// The movie pipeline already pushes 16 bytes (vertex stage); RenoDX appends the injection after it (log-confirmed).
#define RENODX_SLANG_INJECTION_OFFSET 16
#include "./shared.h"

// Replacement for the FMV movie pixel shader. Interface matches the original GLSL exactly:
// set 0 binding 0 combined image sampler, location 0 uv in, location 0 color out, spec constant 0 srgbTarget.
// Injection is the shared.h push constant at offset 0 (the pipeline is expected to have no game push range);
// out-of-range or missing injection (zeros) falls back to the vanilla bilinear sample.

[[vk::constant_id(0)]]
const bool srgbTarget = false;

[[vk::binding(0, 0)]]
Sampler2D movie;

// Catmull-Rom with 5 bilinear taps (9 texel footprint, corners dropped, weights renormalized).
float3 SampleCatmullRom(float2 uv, float2 size) {
  float2 position = uv * size;
  float2 center = floor(position - 0.5f) + 0.5f;
  float2 f = position - center;
  float2 f2 = f * f;
  float2 f3 = f2 * f;
  float2 w0 = f2 - 0.5f * (f3 + f);
  float2 w1 = 1.5f * f3 - 2.5f * f2 + 1.f;
  float2 w3 = 0.5f * (f3 - f2);
  float2 w2 = 1.f - w0 - w1 - w3;
  float2 w12 = w1 + w2;
  float2 tc0 = (center - 1.f) / size;
  float2 tc3 = (center + 2.f) / size;
  float2 tc12 = (center + w2 / w12) / size;

  float3 color = movie.Sample(float2(tc12.x, tc0.y)).rgb * (w12.x * w0.y);
  color += movie.Sample(float2(tc0.x, tc12.y)).rgb * (w0.x * w12.y);
  color += movie.Sample(tc12).rgb * (w12.x * w12.y);
  color += movie.Sample(float2(tc3.x, tc12.y)).rgb * (w3.x * w12.y);
  color += movie.Sample(float2(tc12.x, tc3.y)).rgb * (w12.x * w3.y);
  float weight_sum = (w12.x * w0.y) + (w0.x * w12.y) + (w12.x * w12.y) + (w3.x * w12.y) + (w12.x * w3.y);
  return max(color / weight_sum, 0.f);
}

float4 main(float4 position: SV_Position, [[vk::location(0)]] float2 uv: TEXCOORD0)
    : SV_TARGET {
  float2 size;
  movie.GetDimensions(size.x, size.y);

  float peak = RENODX_PEAK_WHITE_NITS;
  float diffuse = RENODX_DIFFUSE_WHITE_NITS;
  bool valid = (peak >= 1.f && peak <= 10000.f && diffuse >= 1.f && diffuse <= 10000.f
                && shader_injection.fmv_upscaling >= 0.f && shader_injection.fmv_upscaling <= 1.f
                && shader_injection.fmv_autohdr >= 0.f && shader_injection.fmv_autohdr <= 1.f
                && shader_injection.fmv_deband >= 0.f && shader_injection.fmv_deband <= 1.f);

  float3 color;
  if (valid && shader_injection.fmv_upscaling >= 0.5f) {
    color = SampleCatmullRom(uv, size);
  } else {
    color = movie.Sample(uv).rgb;
  }

  if (valid) {
    if (shader_injection.fmv_deband >= 0.5f) {
      // Diagonal neighbours two source texels away; flat gradients (all differences tiny) are replaced by the average.
      float2 texel = 2.f / size;
      float3 n0 = movie.Sample(uv + float2(texel.x, texel.y)).rgb;
      float3 n1 = movie.Sample(uv + float2(-texel.x, texel.y)).rgb;
      float3 n2 = movie.Sample(uv + float2(texel.x, -texel.y)).rgb;
      float3 n3 = movie.Sample(uv + float2(-texel.x, -texel.y)).rgb;
      float3 threshold = 1.5f / 255.f;
      bool flat_area = all(abs(n0 - color) < threshold) && all(abs(n1 - color) < threshold)
                       && all(abs(n2 - color) < threshold) && all(abs(n3 - color) < threshold);
      if (flat_area) {
        color = (color + n0 + n1 + n2 + n3) * 0.2f;
      }
      float2 noise_position = position.xy;
      float noise = renodx::random::Generate(noise_position) + renodx::random::Generate(noise_position + 17.f) - 1.f;
      color += noise * (0.5f / 255.f);
    }

    if (shader_injection.fmv_autohdr >= 0.5f) {
      // Decode like the display chain does (gamma 2.2, 1.0 = Game Brightness), then BT.2446a at the video peak.
      // Same as UpscaleVideoPass: output is linear relative to 203 nits (BT.2408 reference white), which equals
      // Game Brightness after scaling by diffuse / 203. videoPeak = peak / (diffuse / 203).
      float3 linear_color = renodx::color::gamma::DecodeSafe(color, 2.2f);
      float reference_white = renodx::color::bt2408::REFERENCE_WHITE;
      float video_peak = peak * reference_white / diffuse;
      linear_color = renodx::tonemap::inverse::bt2446a::BT709(linear_color, renodx::color::bt709::REFERENCE_WHITE, video_peak);
      linear_color /= reference_white;
      color = renodx::color::gamma::EncodeSafe(linear_color, 2.2f);
    }
  }

  color = max(color, 0.f);  // The inverse tone map and dither can dip slightly below zero.

  if (srgbTarget) {
    // The target is sRGB; the original shader stores the sRGB-decoded value so the hardware re-encode round-trips.
    color = renodx::color::srgb::DecodeSafe(color);
  }

  return float4(color, 1.f);
}
