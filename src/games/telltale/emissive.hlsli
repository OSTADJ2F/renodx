// Batman Emissive Boost, ported from Luma 1 (Luma-Batman Includes/EmissiveBoost.hlsl).
// Scales scene color where the game's per material bloom glow mask is high (neon, lamps). Uniform scale, so the hue is preserved.
// Only called from the HDR paths: emissive_boost is the applied value (the user's, or Auto's for this display), 1 = vanilla.
#ifndef SRC_TELLTALE_EMISSIVE_HLSLI_
#define SRC_TELLTALE_EMISSIVE_HLSLI_

#include "./shared.h"

#define EMISSIVE_MASK_START 0.15
#define EMISSIVE_MASK_END 0.5
#define EMISSIVE_LUMA_START 0.1
#define EMISSIVE_LUMA_END 0.5
// The boost is exactly emissive_boost at the reference neon brightness (1.5, the Auto reference) and scales by (reference / brightness)^power,
// so dim emissives get more and bright ones less. The output stays monotonic in brightness (out ~ brightness^(1 - power)).
#define EMISSIVE_DYNAMIC_REFERENCE 1.5
#define EMISSIVE_DYNAMIC_POWER 0.2

float3 ApplyEmissiveBoost(float3 color, float mask) {
  if (shader_injection.emissive_boost <= 1.0) return color;
  const float max_channel = max(color.x, max(color.y, color.z));
  const float w = smoothstep(EMISSIVE_MASK_START, EMISSIVE_MASK_END, mask) * smoothstep(EMISSIVE_LUMA_START, EMISSIVE_LUMA_END, max_channel);
  const float boost = max(shader_injection.emissive_boost * pow(EMISSIVE_DYNAMIC_REFERENCE / max(max_channel, EMISSIVE_LUMA_START), EMISSIVE_DYNAMIC_POWER), 1.0);
  return color * (1.0 + (boost - 1.0) * w);
}

#endif  // SRC_TELLTALE_EMISSIVE_HLSLI_
