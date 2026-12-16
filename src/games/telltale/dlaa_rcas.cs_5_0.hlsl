// AMD FidelityFX FSR 1 RCAS (robust contrast adaptive sharpening, MIT, GPUOpen), run after DLAA on the scene colour.
// The scene is linear HDR, but RCAS assumes values in 0-1, so it works on a Reinhard compressed copy (x / (1 + x)) and
// decompresses the result. Noise removal is on. Same five tap cross as the original; edges are clamped.

cbuffer RcasConstants : register(b0) {
  // exp2(-stops): 1 is the sharpest, 0.25 the softest (stops 0 to 2)
  float sharpness_scale;
  float3 padding;
};

Texture2D<float4> source_color : register(t0);
RWTexture2D<float4> output_color : register(u0);

static const float RCAS_LIMIT = 0.25 - (1.0 / 16.0);

float3 Compress(float3 color) {
  color = max(color, 0.0);
  return color / (1.0 + color);
}

float3 Decompress(float3 color) {
  color = min(color, 0.9999);
  return color / (1.0 - color);
}

[numthreads(8, 8, 1)]
void main(uint3 thread_id : SV_DispatchThreadID) {
  uint2 size;
  output_color.GetDimensions(size.x, size.y);
  if (thread_id.x >= size.x || thread_id.y >= size.y) return;

  const int2 position = int2(thread_id.xy);
  const int2 last = int2(size) - 1;
  const float4 center_sample = source_color.Load(int3(position, 0));
  const float3 b = Compress(source_color.Load(int3(clamp(position + int2(0, -1), 0, last), 0)).rgb);
  const float3 d = Compress(source_color.Load(int3(clamp(position + int2(-1, 0), 0, last), 0)).rgb);
  const float3 e = Compress(center_sample.rgb);
  const float3 f = Compress(source_color.Load(int3(clamp(position + int2(1, 0), 0, last), 0)).rgb);
  const float3 h = Compress(source_color.Load(int3(clamp(position + int2(0, 1), 0, last), 0)).rgb);

  // Luma times two, as the reference does
  const float bl = b.b * 0.5 + (b.r * 0.5 + b.g);
  const float dl = d.b * 0.5 + (d.r * 0.5 + d.g);
  const float el = e.b * 0.5 + (e.r * 0.5 + e.g);
  const float fl = f.b * 0.5 + (f.r * 0.5 + f.g);
  const float hl = h.b * 0.5 + (h.r * 0.5 + h.g);

  // Noise detection
  float noise = 0.25 * bl + 0.25 * dl + 0.25 * fl + 0.25 * hl - el;
  const float luma_range = max(max(max(bl, dl), max(el, fl)), hl) - min(min(min(bl, dl), min(el, fl)), hl);
  noise = saturate(abs(noise) / max(luma_range, 1e-6));
  noise = -0.5 * noise + 1.0;

  const float3 ring_min = min(min(min(b, d), f), h);
  const float3 ring_max = max(max(max(b, d), f), h);
  const float3 hit_min = ring_min / (4.0 * max(ring_max, 1e-6));
  const float3 hit_max = (1.0 - ring_max) / min(4.0 * ring_min - 4.0, -1e-6);
  const float3 lobes = max(-hit_min, hit_max);
  float lobe = max(-RCAS_LIMIT, min(max(max(lobes.r, lobes.g), lobes.b), 0.0)) * sharpness_scale;
  lobe *= noise;

  const float reciprocal = 1.0 / (4.0 * lobe + 1.0);
  const float3 result = ((b + d + f + h) * lobe + e) * reciprocal;
  output_color[thread_id.xy] = float4(Decompress(result), center_sample.a);
}
