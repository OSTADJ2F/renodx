// Shared by the two Telltale final passes (Batman 0xB63CFF4E, The Walking Dead 0x60C4D3EE), for TONEMAP_TYPE != 0.
// Port of Luma's Final shader (SDR branch) and Luma_Telltale_Output.hlsl (HDR highlights rolloff). The game lights in linear
// and the post chain is linear BT.709, 1 = game paper white.
#ifndef SRC_TELLTALE_FINAL_HLSLI_
#define SRC_TELLTALE_FINAL_HLSLI_

#ifndef TONEMAP_TYPE
#define TONEMAP_TYPE 1  // 0 = exact vanilla math
#endif

#include "./shared.h"
#include "./luma.hlsli"

#if TONEMAP_TYPE != 0
// The UI the mod draws on its own texture (ui.hpp): premultiplied linear colour, coverage in alpha, same size as the output.
// Only read when shader_injection.ui_composite is set (the mod binds the texture for frames with a UI phase).
Texture2D<float4> ui_texture : register(t1);
#endif

float3 HighlightsRolloff(float3 color) {
  float3 c = BT709_To_BT2020(color);
  const float peak = shader_injection.peak_white_nits / shader_injection.diffuse_white_nits;
  const float anchor = min(1.0, 0.8 * peak);
  // Below ~0.65 the curve slightly overshoots the peak and stops being monotonic
  const float strength = max(shader_injection.highlights_rolloff_strength, 0.6);
  // 1 = per channel (very bright colors desaturate toward white, like the vanilla curve), 0 = max channel (keeps hue and saturation)
  if (shader_injection.highlights_rolloff_mode >= 0.5) {
    c = CInfinityRollOff(c, (float3)peak, (float3)anchor, strength);
  } else {
    c = CInfinityRollOffMaxChannel(c, peak, anchor, strength);
  }
  return BT2020_To_BT709(c);
}

// brightness = the game's in-game brightness constants (scale, offset, gamma), pixel_position = SV_Position.xy
float3 ModFinal(float3 source, float3 brightness, float2 pixel_position) {
  float4 ui = (float4)0;
  if (shader_injection.ui_composite > 0.5) {
    ui = ui_texture.Load(int3(int2(pixel_position), 0));
  }
  const float scene_visibility = 1.0 - saturate(ui.a);

  if (shader_injection.display_mode < 0.5) {
    // SDR: the UI blends over the scene at game brightness, then the vanilla math (the in-game brightness slider applies, as in the original)
    float3 c = (source * scene_visibility + ui.rgb) * brightness.x + brightness.y;
    if (shader_injection.sdr_tonemap > 0.5) {
      c = CInfinityRollOff(max(c, 0.0), (float3)1.0, (float3)0.8, 1.0);
    } else {
      c = saturate(c);
    }
    return exp2(log2(c) * brightness.z);
  }
  // HDR: no saturate. The in-game brightness slider is ignored: Game Brightness replaces it, and its gamma pow would also bend the HDR range.
  // The UI composites in linear after the scene's rolloff (so the rolloff never touches it), with its own brightness (Luma's ComposeUI).
  const float ui_scale = shader_injection.graphics_white_nits / shader_injection.diffuse_white_nits;
  return HighlightsRolloff(source) * scene_visibility + ui.rgb * ui_scale;
}

#endif  // SRC_TELLTALE_FINAL_HLSLI_
