/*
 * Copyright (C) 2024 Carlos Lopez
 * SPDX-License-Identifier: MIT
 */

#define ImTextureID ImU64

#define DEBUG_LEVEL_0

#include <deps/imgui/imgui.h>
#include <include/reshade.hpp>

#include <algorithm>
#include <array>
#include <format>
#include <memory>
#include <shared_mutex>
#include <string>
#include <utility>
#include <vector>

#include <embed/shaders.h>

#include "../../mods/shader.hpp"
#include "../../mods/swapchain.hpp"
#include "../../utils/data.hpp"
#include "../../utils/platform.hpp"
#include "../../utils/render.hpp"
#include "../../utils/resource.hpp"
#include "../../utils/settings.hpp"
#include "../../utils/swapchain.hpp"
#include "./bloom_fft.hpp"
#include "./exe_patches.hpp"
#include "./upscale_mip_bias.hpp"
#include "./upscale_patch.hpp"
#include "./upscale_post.hpp"
#include "./motion_blur.hpp"
#include "./mv_capture.hpp"
#include "./mv_fill.hpp"
#include "./mv_pairs.hpp"
#include "./mv_targets.hpp"
#include "./shared.h"
#include "./ui.hpp"

namespace {

namespace ui = deadrising_ui;
namespace settings_ui = renodx::utils::settings;

ShaderInjectData shader_injection;
float bloom_radius = 1.25f;
float mv_view = 0.f;
float motion_blur_object = 1.f;
float motion_blur_camera = 0.f;
float motion_blur_exposure_seconds = 0.5f / 60.f;
float motion_blur_quality = 2.f;

// Hook of the bloom composite draw (PS 0xF45BE8CF). In FFT mode the scene is convolved here and bound to t4 for the shader;
// when the chain fails the shader falls back to the game's bloom.
bool OnBloomCompositeDraw(reshade::api::command_list* cmd_list) {
  static bool logged_hook = false;
  if (!std::exchange(logged_hook, true)) {
    reshade::log::message(reshade::log::level::info,
                          std::format("deadrising: bloom composite hook 0xF45BE8CF seen (bloom type {})", shader_injection.custom_bloom_type).c_str());
  }

  std::array<float, 4> buffer_rect = {};
  const bool fft_active = shader_injection.custom_bloom_type == 2.f
                          && deadrising_bloom_fft::OnDraw(cmd_list, bloom_radius, &buffer_rect);
  shader_injection.custom_bloom_fft_active = fft_active ? 1.f : 0.f;
  shader_injection.custom_bloom_rect_x = buffer_rect[0];
  shader_injection.custom_bloom_rect_y = buffer_rect[1];
  shader_injection.custom_bloom_rect_width = buffer_rect[2];
  shader_injection.custom_bloom_rect_height = buffer_rect[3];
  return true;
}

bool OnHudDraw(reshade::api::command_list* cmd_list) {
  deadrising_upscale::OnHudDraw(cmd_list);
  return true;
}

// Post chain draws that carry the motion vector work (it must not depend on the bloom path, which differs indoors and outdoors).
void OnDepthResolveDrawn(reshade::api::command_list* cmd_list) {
  const bool d3d11 = cmd_list->get_device()->get_api() == reshade::api::device_api::d3d11;
  auto* context = (d3d11 ? reinterpret_cast<ID3D11DeviceContext*>(cmd_list->get_native()) : nullptr);
  deadrising_mv::GpuTimestamp(context, deadrising_mv::internal::GpuStamp::kDepthResolved);
  deadrising_mv::RunFill(cmd_list);
  deadrising_upscale::RunUpscale(cmd_list);
  deadrising_mv::GpuTimestamp(context, deadrising_mv::internal::GpuStamp::kFillEnd);
  deadrising_mv::OnPairFillPoint(cmd_list);
}

// First 0xEF8F5A21 draw of the frame (post-chain scene copy, before bloom): the mod motion blur runs on its t0.
bool OnSceneCopyDraw(reshade::api::command_list* cmd_list) {
  constexpr std::array<uint32_t, 4> SAMPLES_PER_SIDE = {8, 12, 16, 24};
  deadrising_motion_blur::OnSceneCopyDraw(cmd_list, {.enabled = shader_injection.custom_motion_blur_active != 0.f,
                                                     .exposure_seconds = motion_blur_exposure_seconds,
                                                     .object = motion_blur_object,
                                                     .camera = motion_blur_camera,
                                                     .samples_per_side = SAMPLES_PER_SIDE[std::min<size_t>(static_cast<size_t>(motion_blur_quality), SAMPLES_PER_SIDE.size() - 1)]});
  return true;
}

void OnFinalCopyDrawn(reshade::api::command_list* cmd_list) {
  deadrising_mv::OnFinalCopyDrawn(cmd_list, static_cast<uint32_t>(mv_view));
}

#include "./mv/mv_vs_shaders.h"

// The generated shadow receiver and alpha coverage lists are static tables too: one initializer holding every entry needs a
// stack frame larger than the exe's 1 MB reserve.
#pragma push_macro("CustomShaderEntry")
#undef CustomShaderEntry
#define CustomShaderEntry(crc32) {crc32, __##crc32}
inline constexpr StaticShader GENERATED_SHADERS[] = {
#include "./shadow_receiver_shaders.h"
#include "./alpha_coverage_shaders.h"
};
#pragma pop_macro("CustomShaderEntry")

renodx::mods::shader::CustomShaders custom_shaders = {
    CustomShaderEntry(0x2A7B54B6),  // XfFilter levels
    CustomShaderEntry(0xE9297461),  // game motion blur: passes the scene through while the mod motion blur runs
    {0x70C710BF, []() {
       auto shader = renodx::mods::shader::CreateCustomShader(0x70C710BF, __0x70C710BF);  // DOF downsample (BGRA8, HDR-safe encode)
       shader.on_draw = &deadrising_mv::OnDofDraw;
       return shader;
     }()},
    CustomShaderEntry(0x4481B275),  // DOF composite (decode)
    CustomShaderEntry(0x7022789E),  // Poisson DOF (decode)
    CustomShaderEntry(0x738B7C7D),  // HSV shift filter (HDR-safe)
    CustomShaderEntry(0x10960CAC),  // XfSystem PS_Gamma (no HDR clip)
    CustomShaderEntry(0x14E0E517),  // XfSystem PS_GammaBL (no HDR clip)
    CustomShaderEntry(0xC18FCF34),  // XfEnvmap PS_Blend (RGBI-correct blend)
    CustomShaderEntry(0xFF13C7C4),  // XfGridEnvLight PS_ScalingDown (4-tap box)
    CustomShaderEntry(0xD9EADD42),  // XfWater OceanPS (RGBI floor)
    CustomShaderEntry(0x2100D21C),  // XfWater OceanRefractPS (RGBI floor, HDR scattering)
    CustomShaderEntry(0x280B2176),  // XfWater OceanBackFacePS (HDR scattering)
    CustomShaderEntry(0xC968475B),  // XfWater UnderWaterPS (HDR scattering)
    CustomShaderEntry(0xF1F7941E),  // XfFilter FXAA
    {0xF45BE8CF, {.crc32 = 0xF45BE8CF, .code = __0xF45BE8CF, .on_draw = &OnBloomCompositeDraw, .on_drawn = &deadrising_bloom_fft::OnDrawn}},  // XfFilter PS_GlareFinal (bloom composite)
    {0x074A7CBC, {.crc32 = 0x074A7CBC, .on_drawn = &OnDepthResolveDrawn}},  // scene depth resolve (r32_float): fills the final motion vectors
    {0xB386E93D, {.crc32 = 0xB386E93D, .on_draw = &OnHudDraw}},  // HUD pixel shader: viewport evidence for the render-size test
    {0xEF8F5A21, {.crc32 = 0xEF8F5A21, .on_draw = &OnSceneCopyDraw, .on_drawn = &OnFinalCopyDrawn}},  // scene/final copy: the final one draws the motion vector debug view
    // CustomSwapchainShader(0x00000000),
    // BypassShaderEntry(0x00000000),
    // __ALL_CUSTOM_SHADERS
};

float force_anisotropy = 1.f;
float shadow_resolution = 1.f;
float dynamic_quality = 1.f;
float lens_flares = 0.f;
float mv_palette_lines = 0.f;
float texture_sharpness = 1.f;
float msaa_resolve = 1.f;
float upscaler = 0.f;
float upscale_quality = 0.f;
float upscale_sharpness = 0.5f;

// Section titles, in panel order.
constexpr const char* TONE_MAPPING_SECTION = "Tone Mapping";
constexpr const char* COLOR_GRADING_SECTION = "PRISM Grading";
constexpr const char* DISPLAY_OUTPUT_SECTION = "Display Output";
constexpr const char* BLOOM_SECTION = "Bloom";
constexpr const char* IMAGE_QUALITY_SECTION = "Image Quality";
constexpr const char* UPSCALING_SECTION = "Upscaling";
constexpr const char* ADVANCED_SECTION = "Advanced";
constexpr const char* MOTION_BLUR_SECTION = "Motion Blur";
constexpr const char* ABOUT_SECTION = "About";

constexpr std::array<const char*, 9> SECTIONS = {TONE_MAPPING_SECTION, COLOR_GRADING_SECTION, DISPLAY_OUTPUT_SECTION, BLOOM_SECTION, IMAGE_QUALITY_SECTION, MOTION_BLUR_SECTION, UPSCALING_SECTION, ADVANCED_SECTION, ABOUT_SECTION};
constexpr const char* UI_CONFIG_SECTION = "renodx-deadrising-ui";

constexpr float UPSCALER_OFF = 0.f;
constexpr float UPSCALER_DLSS_CHOICE = 1.f;
constexpr float UPSCALER_FSR_CHOICE = 2.f;
// True only when the selected upscaler can actually run.
inline bool UpscalerWorks() {
  if (upscaler == UPSCALER_DLSS_CHOICE) return deadrising_upscale::DlssAvailable(nullptr);
  if (upscaler == UPSCALER_FSR_CHOICE) return deadrising_upscale::Fsr2Available(nullptr);
  return false;
}

// Scaling ratio (screen / render) per Quality label.
constexpr std::array<float, 5> UPSCALE_RATIOS = {1.0f, 1.5f, 1.7f, 2.0f, 3.0f};

// Persists each section's open/closed state in ReShade.ini. Must run from the sticky title's on_draw, before any
// section is drawn: the first call seeds ImGui's state storage, later calls write changes back.
void SyncSectionStates(const char* current_setting_label) {
  static std::array<int, SECTIONS.size()> last_open = {};
  static bool seeded = false;

  // The section tree nodes are hashed outside the setting's PushID scope.
  ImGui::PopID();
  ImGuiStorage* storage = ImGui::GetStateStorage();
  for (size_t i = 0; i < SECTIONS.size(); i++) {
    const ImGuiID id = ImGui::GetID(SECTIONS[i]);
    if (!seeded) {
      int open = 0;
      reshade::get_config_value(nullptr, UI_CONFIG_SECTION, SECTIONS[i], open);
      storage->SetInt(id, open);
      last_open[i] = open;
    } else {
      const int open = storage->GetInt(id, 0) != 0 ? 1 : 0;
      if (open != last_open[i]) {
        last_open[i] = open;
        reshade::set_config_value(nullptr, UI_CONFIG_SECTION, SECTIONS[i], open);
      }
    }
  }
  seeded = true;
  ImGui::PushID(std::format("##Key{}", current_setting_label).c_str());
}

settings_ui::Setting* SectionHeader(const char* section, const char* caption) {
  return new settings_ui::Setting{
      .value_type = settings_ui::SettingValueType::CUSTOM,
      .label = std::format("##{} header", section),
      .section = section,
      .tint = ui::TINT_SECTION,
      .on_draw = [caption]() { return ui::DrawCaption(caption); },
  };
}

settings_ui::Settings settings = {
    new settings_ui::Setting{
        .value_type = settings_ui::SettingValueType::TEXT,
        .label = "RenoDX for Dead Rising Made By Ostad Gaming",
        .tint = ui::TINT_TITLE,
        .is_sticky = true,
    },
    new settings_ui::Setting{
        .value_type = settings_ui::SettingValueType::CUSTOM,
        .label = "Ko-fi",
        .on_draw = []() {
          SyncSectionStates("Ko-fi");
          constexpr ImU32 kofi_red = IM_COL32(255, 94, 91, 255);
          constexpr ImU32 kofi_red_hover = IM_COL32(255, 120, 117, 255);
          constexpr ImU32 kofi_white = IM_COL32_WHITE;
          constexpr const char* kofi_text = "Buy Ostad a coffee";

          const float height = ImGui::GetFrameHeight() * 1.4f;
          const bool clicked = ImGui::InvisibleButton("##kofi", ImVec2(ImGui::GetContentRegionAvail().x, height));
          const bool hovered = ImGui::IsItemHovered();
          if (hovered) {
            ImGui::SetTooltip("Opens ko-fi.com/ostadgaming");
          }

          const ImVec2 min = ImGui::GetItemRectMin();
          const ImVec2 max = ImGui::GetItemRectMax();
          ImDrawList* draw_list = ImGui::GetWindowDrawList();
          draw_list->AddRectFilled(min, max, hovered ? kofi_red_hover : kofi_red, height * 0.5f);

          // Logo: white cup with a ring handle on the right and a red heart inside the cup.
          const float logo_size = height * 0.5f;
          const float logo_gap = logo_size * 0.5f;
          const ImVec2 text_size = ImGui::CalcTextSize(kofi_text);
          const float content_width = logo_size + logo_gap + text_size.x;
          const float logo_x = min.x + ((max.x - min.x) - content_width) * 0.5f;
          const float center_y = (min.y + max.y) * 0.5f;

          const float cup_right = logo_x + logo_size * 0.75f;
          draw_list->AddRectFilled({logo_x, center_y - logo_size * 0.4f}, {cup_right, center_y + logo_size * 0.4f}, kofi_white,
                                   logo_size * 0.12f);
          draw_list->AddCircle({cup_right, center_y}, logo_size * 0.22f, kofi_white, 16, logo_size * 0.1f);
          const float heart_x = logo_x + logo_size * 0.375f;
          const float heart_y = center_y + logo_size * 0.02f;
          draw_list->AddCircleFilled({heart_x - logo_size * 0.09f, heart_y - logo_size * 0.05f}, logo_size * 0.1f, kofi_red, 12);
          draw_list->AddCircleFilled({heart_x + logo_size * 0.09f, heart_y - logo_size * 0.05f}, logo_size * 0.1f, kofi_red, 12);
          draw_list->AddTriangleFilled({heart_x - logo_size * 0.18f, heart_y - logo_size * 0.01f},
                                       {heart_x + logo_size * 0.18f, heart_y - logo_size * 0.01f}, {heart_x, heart_y + logo_size * 0.18f},
                                       kofi_red);

          const ImVec2 text_pos = {logo_x + logo_size + logo_gap, center_y - text_size.y * 0.5f};
          draw_list->AddText(text_pos, kofi_white, kofi_text);

          if (clicked) {
            renodx::utils::platform::LaunchURL("https://ko-fi.com/ostadgaming");
          }
          return false;
        },
        .is_sticky = true,
    },
    new settings_ui::Setting{
        .value_type = settings_ui::SettingValueType::BUTTON,
        .label = "Reset All",
        .tooltip = "Restores every setting in this panel to its default value.",
        .tint = ui::TINT_RESET,
        .on_change = []() { settings_ui::ResetSettings(); },
    },

    // Tone Mapping
    SectionHeader(TONE_MAPPING_SECTION, "Display range and brightness."),
    new settings_ui::Setting{
        .key = "ToneMapType",
        .binding = &shader_injection.tone_map_type,
        .value_type = settings_ui::SettingValueType::INTEGER,
        .default_value = 1.f,
        .can_reset = true,
        .label = "Tone Mapper",
        .section = TONE_MAPPING_SECTION,
        .tooltip = "Sets the tone mapper type. Vanilla keeps the game's own tone mapping; the Gamma setting still applies.",
        .labels = {"Vanilla", "PRISM"},
        .parse = [](float value) {
          return value == 0.f ? 0.f : 5.f;  // PRISM is shader value 5; old saved indices 1-4 map to PRISM
        },
    },
    new settings_ui::Setting{
        .key = "ToneMapPeakNits",
        .binding = &shader_injection.peak_white_nits,
        .default_value = 1000.f,
        .can_reset = true,
        .label = "Peak Brightness",
        .section = TONE_MAPPING_SECTION,
        .tooltip = "Sets the value of peak white in nits.",
        .min = 48.f,
        .max = 4000.f,
        .is_enabled = []() { return shader_injection.tone_map_type != 0.f; },
    },
    new settings_ui::Setting{
        .key = "ToneMapGameNits",
        .binding = &shader_injection.diffuse_white_nits,
        .default_value = 203.f,
        .label = "Game Brightness",
        .section = TONE_MAPPING_SECTION,
        .tooltip = "Sets the value of 100% white in nits.",
        .min = 48.f,
        .max = 500.f,
        .is_enabled = []() { return shader_injection.tone_map_type != 0.f; },
    },
    new settings_ui::Setting{
        .key = "ToneMapUINits",
        .binding = &shader_injection.graphics_white_nits,
        .default_value = 203.f,
        .label = "UI Brightness",
        .section = TONE_MAPPING_SECTION,
        .tooltip = "Sets the brightness of UI and HUD elements in nits.",
        .min = 48.f,
        .max = 500.f,
        .is_enabled = []() { return shader_injection.tone_map_type != 0.f; },
    },
    new settings_ui::Setting{
        .key = "GammaMode",
        .binding = &shader_injection.custom_gamma_mode,
        .value_type = settings_ui::SettingValueType::INTEGER,
        .default_value = 1.f,
        .label = "Gamma",
        .section = TONE_MAPPING_SECTION,
        .tooltip = "Xbox 360 applies the console's darker display gamma (about 2.5 vs 2.2) with deeper near-black.",
        .labels = {"PC", "Xbox 360"},
    },

    // Color Grading
    SectionHeader(COLOR_GRADING_SECTION, "Exposure, shoulder, contrast and color."),
    new settings_ui::Setting{
        .key = "PrismExposure",
        .binding = &shader_injection.prism_exposure,
        .default_value = 0.f,
        .label = "Exposure (stops)",
        .section = COLOR_GRADING_SECTION,
        .tooltip = "Scene exposure in stops; the input is multiplied by 2^value.",
        .min = -10.f,
        .max = 10.f,
        .format = "%.2f",
        .is_enabled = []() { return shader_injection.tone_map_type != 0.f; },
    },
    new settings_ui::Setting{
        .key = "PrismShoulder",
        .binding = &shader_injection.prism_shoulder,
        .value_type = settings_ui::SettingValueType::INTEGER,
        .default_value = 0.f,
        .label = "Prism shoulder",
        .section = COLOR_GRADING_SECTION,
        .tooltip = "Highlight shoulder type.",
        .labels = {"C∞ Reinhard-based", "C∞ rolloff"},
        .is_enabled = []() { return shader_injection.tone_map_type != 0.f; },
    },
    new settings_ui::Setting{
        .key = "PrismCompression",
        .binding = &shader_injection.prism_compression,
        .default_value = 5.f,
        .label = "Compression",
        .section = COLOR_GRADING_SECTION,
        .tooltip = "Rolloff compression strength (rolloff shoulder only).",
        .min = 1.f,
        .max = 5.f,
        .format = "%.2f",
        .is_enabled = []() { return shader_injection.tone_map_type != 0.f && shader_injection.prism_shoulder == 1.f; },
    },
    new settings_ui::Setting{
        .key = "PrismWhiteClip",
        .binding = &shader_injection.prism_white_clip,
        .default_value = 100.f,
        .label = "White clip",
        .section = COLOR_GRADING_SECTION,
        .tooltip = "White clip strength.",
        .min = 1.f,
        .max = 100.f,
        .format = "%.0f",
        .is_enabled = []() { return shader_injection.tone_map_type != 0.f; },
    },
    new settings_ui::Setting{
        .key = "PrismContrastMode",
        .binding = &shader_injection.prism_contrast_mode,
        .value_type = settings_ui::SettingValueType::INTEGER,
        .default_value = 0.f,
        .label = "Contrast mode",
        .section = COLOR_GRADING_SECTION,
        .tooltip = "Contrast function.",
        .labels = {"Pow", "Anchored"},
        .is_enabled = []() { return shader_injection.tone_map_type != 0.f; },
    },
    new settings_ui::Setting{
        .key = "PrismSaturation",
        .binding = &shader_injection.prism_saturation,
        .default_value = 1.f,
        .label = "Saturation",
        .section = COLOR_GRADING_SECTION,
        .tooltip = "Overall color intensity.",
        .min = 0.f,
        .max = 2.f,
        .format = "%.2f",
        .is_enabled = []() { return shader_injection.tone_map_type != 0.f; },
    },
    new settings_ui::Setting{
        .key = "PrismHighlightSaturation",
        .binding = &shader_injection.prism_highlight_saturation,
        .default_value = 1.f,
        .label = "Highlight sat.",
        .section = COLOR_GRADING_SECTION,
        .tooltip = "Color intensity in highlights.",
        .min = 0.f,
        .max = 2.f,
        .format = "%.2f",
        .is_enabled = []() { return shader_injection.tone_map_type != 0.f; },
    },
    new settings_ui::Setting{
        .key = "PrismBlowout",
        .binding = &shader_injection.prism_blowout,
        .default_value = 0.f,
        .label = "Blowout / dechroma",
        .section = COLOR_GRADING_SECTION,
        .tooltip = "Highlight desaturation from overexposure.",
        .min = 0.f,
        .max = 1.f,
        .format = "%.2f",
        .is_enabled = []() { return shader_injection.tone_map_type != 0.f; },
    },
    new settings_ui::Setting{
        .key = "PrismHighlightIntensity",
        .binding = &shader_injection.prism_highlight_intensity,
        .default_value = 1.f,
        .label = "Highlight intensity",
        .section = COLOR_GRADING_SECTION,
        .tooltip = "Brightness of highlights.",
        .min = 0.f,
        .max = 2.f,
        .format = "%.2f",
        .is_enabled = []() { return shader_injection.tone_map_type != 0.f; },
    },
    new settings_ui::Setting{
        .key = "PrismHighlightDefinition",
        .binding = &shader_injection.prism_highlight_definition,
        .default_value = 1.f,
        .label = "Highlight definition",
        .section = COLOR_GRADING_SECTION,
        .tooltip = "Detail and separation within highlights.",
        .min = 0.f,
        .max = 2.5f,
        .format = "%.2f",
        .is_enabled = []() { return shader_injection.tone_map_type != 0.f; },
    },
    new settings_ui::Setting{
        .key = "PrismContrast",
        .binding = &shader_injection.prism_contrast,
        .default_value = 1.075f,
        .label = "Contrast",
        .section = COLOR_GRADING_SECTION,
        .tooltip = "Separation between dark and bright areas.",
        .min = 0.f,
        .max = 2.5f,
        .format = "%.3f",
        .is_enabled = []() { return shader_injection.tone_map_type != 0.f; },
    },
    new settings_ui::Setting{
        .key = "PrismShadowSoftness",
        .binding = &shader_injection.prism_shadow_softness,
        .default_value = 1.f,
        .label = "Shadow softness",
        .section = COLOR_GRADING_SECTION,
        .tooltip = "Softness of the shadow roll-off.",
        .min = 0.f,
        .max = 2.5f,
        .format = "%.2f",
        .is_enabled = []() { return shader_injection.tone_map_type != 0.f; },
    },
    new settings_ui::Setting{
        .key = "PrismShadowBrightness",
        .binding = &shader_injection.prism_shadow_brightness,
        .default_value = 1.f,
        .label = "Shadow brightness",
        .section = COLOR_GRADING_SECTION,
        .tooltip = "Brightness of shadows.",
        .min = 0.f,
        .max = 2.f,
        .format = "%.2f",
        .is_enabled = []() { return shader_injection.tone_map_type != 0.f; },
    },
    new settings_ui::Setting{
        .key = "PrismDeepShadow",
        .binding = &shader_injection.prism_deep_shadow,
        .default_value = 0.f,
        .label = "Deep shadow",
        .section = COLOR_GRADING_SECTION,
        .tooltip = "Lift or deepening of the darkest tones.",
        .min = 0.f,
        .max = 1.f,
        .format = "%.3f",
        .is_enabled = []() { return shader_injection.tone_map_type != 0.f; },
    },
    new settings_ui::Setting{
        .key = "PrismAnchorIn",
        .binding = &shader_injection.prism_anchor_in,
        .default_value = 0.18f,
        .label = "Anchor in",
        .section = COLOR_GRADING_SECTION,
        .tooltip = "Input mid-gray anchor.",
        .min = 0.01f,
        .max = 1.f,
        .format = "%.3f",
        .is_enabled = []() { return shader_injection.tone_map_type != 0.f; },
    },
    new settings_ui::Setting{
        .key = "PrismAnchorOut",
        .binding = &shader_injection.prism_anchor_out,
        .default_value = 0.18f,
        .label = "Anchor out",
        .section = COLOR_GRADING_SECTION,
        .tooltip = "Output mid-gray anchor.",
        .min = 0.01f,
        .max = 1.f,
        .format = "%.3f",
        .is_enabled = []() { return shader_injection.tone_map_type != 0.f; },
    },

    // Motion Blur
    SectionHeader(MOTION_BLUR_SECTION, "Per-object blur from the game's motion vectors. Replaces the game's own motion blur."),
    new settings_ui::Setting{
        .key = "MotionBlur",
        .binding = &shader_injection.custom_motion_blur_active,
        .value_type = settings_ui::SettingValueType::INTEGER,
        .default_value = 1.f,
        .can_reset = true,
        .label = "Motion Blur",
        .section = MOTION_BLUR_SECTION,
        .tooltip = "Turns the mod's motion blur on and replaces the game's own motion blur. Needs the game's Anti-Aliasing option set to something other than MSAA.\n"
                   "Default: On",
        .labels = {"Off", "On"},
    },
    new settings_ui::Setting{
        .key = "MotionBlurStrength",
        .binding = &motion_blur_exposure_seconds,
        .default_value = 50.f,
        .label = "Blur Strength",
        .section = MOTION_BLUR_SECTION,
        .tooltip = "How long the blur streaks are. 50% is a 1/120 s shutter (a 180 degree film shutter at 60 fps). "
                   "The blur looks the same at any frame rate.\n"
                   "Default: 50",
        .parse = [](float value) { return (value / 100.f) / 60.f; },
        .is_visible = []() { return shader_injection.custom_motion_blur_active != 0.f; },
    },
    new settings_ui::Setting{
        .key = "MotionBlurObject",
        .binding = &motion_blur_object,
        .default_value = 100.f,
        .label = "Moving Objects",
        .section = MOTION_BLUR_SECTION,
        .tooltip = "How much moving characters, zombies and thrown items are blurred.\n"
                   "Default: 100",
        .parse = [](float value) { return value / 100.f; },
        .is_visible = []() { return shader_injection.custom_motion_blur_active != 0.f; },
    },
    new settings_ui::Setting{
        .key = "MotionBlurCamera",
        .binding = &motion_blur_camera,
        .default_value = 0.f,
        .label = "Camera Movement",
        .section = MOTION_BLUR_SECTION,
        .tooltip = "How much turning or moving the camera blurs the whole picture.\n"
                   "Default: 0",
        .parse = [](float value) { return value / 100.f; },
        .is_visible = []() { return shader_injection.custom_motion_blur_active != 0.f; },
    },
    new settings_ui::Setting{
        .key = "MotionBlurQuality",
        .binding = &motion_blur_quality,
        .value_type = settings_ui::SettingValueType::INTEGER,
        .default_value = 2.f,
        .can_reset = true,
        .label = "Quality",
        .section = MOTION_BLUR_SECTION,
        .tooltip = "Samples taken along each side of the blur: Low 8, Medium 12, High 16, Ultra 24. Higher is smoother and costs more GPU time.\n"
                   "Default: High",
        .labels = {"Low", "Medium", "High", "Ultra"},
        .is_visible = []() { return shader_injection.custom_motion_blur_active != 0.f; },
    },
    new settings_ui::Setting{
        .value_type = settings_ui::SettingValueType::CUSTOM,
        .label = "##MotionBlurStatus",
        .section = MOTION_BLUR_SECTION,
        .on_draw = []() {
          const bool active = deadrising_motion_blur::StatusActive();
          ImGui::PushStyleColor(ImGuiCol_Text, ui::WithAlpha(ui::OFF_WHITE, active ? 0.55f : 0.9f));
          ImGui::Text("Status: %s", deadrising_motion_blur::StatusText());
          ImGui::PopStyleColor();
          return false;
        },
        .is_visible = []() { return shader_injection.custom_motion_blur_active != 0.f; },
    },

    // Display Output
    SectionHeader(DISPLAY_OUTPUT_SECTION, "Output color space."),
    new settings_ui::Setting{
        .key = "SwapChainCustomColorSpace",
        .binding = &shader_injection.swap_chain_custom_color_space,
        .value_type = settings_ui::SettingValueType::INTEGER,
        .default_value = 0.f,
        .label = "Custom Color Space",
        .section = DISPLAY_OUTPUT_SECTION,
        .tooltip = "Selects output color space"
                   "\nOff for no conversion (BT.709 D65)."
                   "\nJPN Modern for BT.709 D93."
                   "\nUS CRT for BT.601 (NTSC-U)."
                   "\nJPN CRT for BT.601 ARIB-TR-B9 D93 (NTSC-J)."
                   "\nDefault: Off",
        .labels = {
            "Off",
            "JPN Modern",
            "US CRT",
            "JPN CRT",
        },
    },

    // Bloom
    SectionHeader(BLOOM_SECTION, "Glow around bright lights."),
    new settings_ui::Setting{
        .key = "BloomMode",
        .binding = &shader_injection.custom_bloom_type,
        .value_type = settings_ui::SettingValueType::INTEGER,
        .default_value = 1.f,
        .can_reset = true,
        .label = "Bloom Mode",
        .section = BLOOM_SECTION,
        .tooltip = "Game is the game's bloom. Vanilla+ adds the game's bloom in linear light: same glow, no washed-out highlights. FFT convolves the scene with a large glare kernel on the GPU in linear light "
                   "and replaces the game's bloom, star and ghost lens flares."
                   "\nDefault: Vanilla+",
        .labels = {"Game", "Vanilla+", "FFT"},
    },
    new settings_ui::Setting{
        .key = "BloomStrength",
        .binding = &shader_injection.custom_bloom_strength,
        .default_value = 50.f,
        .label = "Strength",
        .section = BLOOM_SECTION,
        .tooltip = "How much glow is blended into the image. Default: 50.",
        .parse = [](float value) { return 0.2f * (value / 100.f) * (value / 100.f); },
        .is_visible = []() { return shader_injection.custom_bloom_type == 2.f; },
    },
    new settings_ui::Setting{
        .key = "BloomRadius",
        .binding = &bloom_radius,
        .default_value = 50.f,
        .label = "Radius",
        .section = BLOOM_SECTION,
        .tooltip = "Width of the glow. Default: 50.",
        .parse = [](float value) { return 0.5f + value * 0.015f; },
        .is_visible = []() { return shader_injection.custom_bloom_type == 2.f; },
    },

    // Image Quality
    SectionHeader(IMAGE_QUALITY_SECTION, "Filtering and anti-aliasing."),
    new settings_ui::Setting{
        .key = "ForceAnisotropy",
        .binding = &force_anisotropy,
        .value_type = settings_ui::SettingValueType::INTEGER,
        .default_value = 1.f,
        .label = "Anisotropic Filtering",
        .section = IMAGE_QUALITY_SECTION,
        .tooltip = "Forces 16x anisotropic filtering on the game's wrapping material samplers. "
                   "Applies after a game restart (samplers are created at load)."
                   "\nDefault: 16x",
        .labels = {"Game (3x)", "16x"},
    },
    new settings_ui::Setting{
        .key = "TextureSharpness",
        .binding = &texture_sharpness,
        .value_type = settings_ui::SettingValueType::INTEGER,
        .default_value = 1.f,
        .can_reset = true,
        .label = "Texture Sharpness",
        .section = IMAGE_QUALITY_SECTION,
        .tooltip = "Mip LOD bias on the game's wrapping material samplers: negative values keep textures sharper at a distance "
                   "(Sharp -0.5, Sharper -1.0), at the cost of some shimmer. "
                   "Applies after a game restart (samplers are created at load)."
                   "\nDefault: Sharp",
        .labels = {"Game", "Sharp", "Sharper"},
    },
    new settings_ui::Setting{
        .key = "ShadowResolution",
        .binding = &shadow_resolution,
        .value_type = settings_ui::SettingValueType::INTEGER,
        .default_value = 1.f,
        .can_reset = true,
        .label = "Shadow Resolution",
        .section = IMAGE_QUALITY_SECTION,
        .tooltip = "Size of each of the three shadow map cascades. Game keeps the size of the in-game Shadow Quality option; "
                   "4096 and 8192 replace it for every quality level above Off. 8192 uses much more video memory."
                   "\nDefault: 4096",
        .labels = {"Game", "4096", "8192"},
    },
    new settings_ui::Setting{
        .key = "DynamicQuality",
        .binding = &dynamic_quality,
        .value_type = settings_ui::SettingValueType::INTEGER,
        .default_value = 1.f,
        .can_reset = true,
        .label = "Dynamic Quality",
        .section = IMAGE_QUALITY_SECTION,
        .tooltip = "The game lowers bloom and distant-detail quality when frame time rises. "
                   "Always Full disables that controller and keeps full quality. Applies live."
                   "\nDefault: Always Full",
        .labels = {"Game", "Always Full"},
    },
    new settings_ui::Setting{
        .key = "LensFlares",
        .binding = &lens_flares,
        .value_type = settings_ui::SettingValueType::INTEGER,
        .default_value = 0.f,
        .can_reset = true,
        .label = "Lens Flares",
        .section = IMAGE_QUALITY_SECTION,
        .tooltip = "Star + Ghost enables the game's star and ghost lens flare passes even where the scene data turns them off. "
                   "Applies live."
                   "\nDefault: Game",
        .labels = {"Game", "Star + Ghost"},
    },
    new settings_ui::Setting{
        .key = "FXAAMode",
        .binding = &shader_injection.custom_fxaa_mode,
        .value_type = settings_ui::SettingValueType::INTEGER,
        .default_value = 1.f,
        .can_reset = true,
        .label = "FXAA",
        .section = IMAGE_QUALITY_SECTION,
        .tooltip = "Applies when the game's anti-aliasing option is set to FXAA.\n"
                   "Improved uses a longer edge search and subpixel blending.\n"
                   "Default: Improved",
        .labels = {"Game", "Improved"},
    },
    new settings_ui::Setting{
        .key = "MSAAResolve",
        .binding = &msaa_resolve,
        .value_type = settings_ui::SettingValueType::INTEGER,
        .default_value = 1.f,
        .can_reset = true,
        .label = "MSAA Resolve",
        .section = IMAGE_QUALITY_SECTION,
        .tooltip = "Applies when the game's anti-aliasing option is set to MSAA.\n"
                   "HDR-Aware weights each sample by its brightness so bright highlights do not alias on edges.\n"
                   "Default: HDR-Aware",
        .labels = {"Game", "HDR-Aware"},
    },
    new settings_ui::Setting{
        .key = "ShadowFiltering",
        .binding = &shader_injection.custom_shadow_quality,
        .value_type = settings_ui::SettingValueType::INTEGER,
        .default_value = 1.f,
        .can_reset = true,
        .label = "Shadow Filtering",
        .section = IMAGE_QUALITY_SECTION,
        .tooltip = "Filtering of the shadow maps on receivers.\n"
                   "Soft uses the game's wider 4x4-tap filter everywhere. Softer widens it to 6x6 taps.\n"
                   "Default: Soft",
        .labels = {"Game", "Soft", "Softer"},
    },
    new settings_ui::Setting{
        .key = "AlphaToCoverage",
        .binding = &shader_injection.custom_alpha_coverage,
        .value_type = settings_ui::SettingValueType::INTEGER,
        .default_value = 1.f,
        .can_reset = true,
        .label = "Alpha To Coverage",
        .section = IMAGE_QUALITY_SECTION,
        .tooltip = "MSAA only",
        .labels = {"Game", "Smooth"},
    },

    // Upscaling
    SectionHeader(UPSCALING_SECTION, "Renders the 3D scene at a lower resolution and upscales it."),
    new settings_ui::Setting{
        .key = "Upscaler",
        .binding = &upscaler,
        .value_type = settings_ui::SettingValueType::INTEGER,
        .default_value = 0.f,
        .can_reset = true,
        .label = "Upscaler",
        .section = UPSCALING_SECTION,
        .tooltip = "DLSS needs an NVIDIA RTX GPU, nvngx_dlss.dll next to the game executable. FSR 2.2.1 runs on any GPU with Direct3D 11 feature level 11_0. Motion vectors turn on automatically while an upscaler is selected. If it cannot run, the reason is shown below and the picture stays unscaled.\n"
                   "Default: Off",
        .labels = {"Off", "DLSS", "FSR 2.2.1"},
    },
    new settings_ui::Setting{
        .value_type = settings_ui::SettingValueType::CUSTOM,
        .label = "##Upscaler status",
        .section = UPSCALING_SECTION,
        .on_draw = []() {
          std::string reason;
          if (upscaler == UPSCALER_DLSS_CHOICE && !deadrising_upscale::DlssAvailable(&reason)) {
            ImGui::TextColored(ImVec4(1.f, 0.45f, 0.35f, 1.f), "DLSS unavailable: %s", reason.c_str());
          } else if (upscaler == UPSCALER_FSR_CHOICE && !deadrising_upscale::Fsr2Available(&reason)) {
            ImGui::TextColored(ImVec4(1.f, 0.45f, 0.35f, 1.f), "FSR 2.2.1 unavailable: %s", reason.c_str());
          }
          return false;
        },
        .is_visible = []() { return upscaler != UPSCALER_OFF; },
    },
    new settings_ui::Setting{
        .key = "UpscaleQuality",
        .binding = &upscale_quality,
        .value_type = settings_ui::SettingValueType::INTEGER,
        .default_value = 0.f,
        .can_reset = true,
        .label = "Quality",
        .section = UPSCALING_SECTION,
        .tooltip = "Render resolution as a fraction of the screen (ratio = screen / render).\n"
                   "Native AA renders at full resolution.\n"
                   "Default: Native AA",
        .labels = {"Native AA (1.0x)", "Quality (1.5x)", "Balanced (1.7x)", "Performance (2.0x)", "Ultra Performance (3.0x)"},
        .is_enabled = UpscalerWorks,
        .is_visible = []() { return upscaler != UPSCALER_OFF; },
    },
    new settings_ui::Setting{
        .key = "UpscaleSharpness",
        .binding = &upscale_sharpness,
        .default_value = 0.5f,
        .can_reset = true,
        .label = "Sharpness",
        .section = UPSCALING_SECTION,
        .tooltip = "Sharpening strength (RCAS) of the FSR upscaler. DLSS has no sharpening.\n"
                   "Default: 0.5",
        .min = 0.f,
        .max = 1.f,
        .format = "%.2f",
        .is_enabled = UpscalerWorks,
        .is_visible = []() { return upscaler == UPSCALER_FSR_CHOICE; },
    },

    // Advanced
    SectionHeader(ADVANCED_SECTION, "Diagnostics."),
    new settings_ui::Setting{
        .value_type = settings_ui::SettingValueType::BUTTON,
        .label = "Log motion data",
        .section = ADVANCED_SECTION,
        .tooltip = "Writes motion capture statistics for the next 600 presents (about 10 s) to re\\velocity\\runtime\\mvcap.txt. Diagnostic only.",
        .on_change = []() { deadrising_mv::Arm(); },
    },
    new settings_ui::Setting{
        .value_type = settings_ui::SettingValueType::BUTTON,
        .label = "Capture MV pairs",
        .section = ADVANCED_SECTION,
        .tooltip = "Needs an upscaler or Motion Vectors View active. Starts 1.5 s after the click (close the overlay and act): captures 4 frame pairs 0.75 s apart to re\\velocity\\runtime\\pair<k>_*.bin and pair<k>.json for validate_mv.py.",
        .on_change = []() { deadrising_mv::RequestPairCapture(); },
    },
    new settings_ui::Setting{
        .key = "MvView",
        .binding = &mv_view,
        .value_type = settings_ui::SettingValueType::INTEGER,
        .default_value = 0.f,
        .label = "Motion Vectors View",
        .section = ADVANCED_SECTION,
        .tooltip = "Shows the final motion vectors instead of the picture (drawn at the final copy). Motion vectors are captured while this view is not Off.\n"
                   "Vectors: red and green are the motion (0.01 of the screen is full scale, mid grey is still), blue is its length.\n"
                   "Magnitude: grey, 2 pixels of motion is white.",
        .labels = {"Off", "Vectors", "Magnitude"},
    },
    new settings_ui::Setting{
        .key = "MvPaletteLines",
        .binding = &mv_palette_lines,
        .value_type = settings_ui::SettingValueType::INTEGER,
        .default_value = 0.f,
        .label = "Log palette lines",
        .section = ADVANCED_SECTION,
        .tooltip = "Adds a line per moving constant-palette object to the motion log. Off keeps the log from skewing timing.",
        .labels = {"Off", "On"},
        .on_change_value = [](float, float current) { deadrising_mv::SetPaletteLines(current == 1.f); },
    },
    new settings_ui::Setting{
        .value_type = settings_ui::SettingValueType::CUSTOM,
        .label = "Motion capture counters",
        .section = ADVANCED_SECTION,
        .on_draw = []() {
          ImGui::TextUnformatted(std::format("Node setups last frame: {}  Material draws last frame: {}",
                                             deadrising_mv::NodeSetupsLastFrame(), deadrising_mv::MaterialDrawsLastFrame()).c_str());
          return false;
        },
    },

    // About
    SectionHeader(ABOUT_SECTION, "Credits and community."),
    new settings_ui::Setting{
        .value_type = settings_ui::SettingValueType::TEXT,
        .label = "Unofficial community HDR mod built with RenoDX by Carlos Lopez (clshortfuse) and contributors. Not affiliated with Capcom.",
        .section = ABOUT_SECTION,
    },
    new settings_ui::Setting{
        .value_type = settings_ui::SettingValueType::BUTTON,
        .label = "RenoDX Discord",
        .section = ABOUT_SECTION,
        .tooltip = "Opens the RenoDX Discord server.",
        .tint = ui::TINT_LINK,
        .on_change = []() { renodx::utils::platform::LaunchURL("https://discord.gg/f26DgNxcx"); },
    },
};

void OnPresetOff() {
  renodx::utils::settings::UpdateSetting("ToneMapType", 0.f);
  renodx::utils::settings::UpdateSetting("ToneMapGameNits", 203.f);
  renodx::utils::settings::UpdateSetting("ToneMapUINits", 203.f);
  renodx::utils::settings::UpdateSetting("PrismShoulder", 0.f);
  renodx::utils::settings::UpdateSetting("PrismContrastMode", 0.f);
  renodx::utils::settings::UpdateSetting("PrismCompression", 5.f);
  renodx::utils::settings::UpdateSetting("PrismWhiteClip", 100.f);
  renodx::utils::settings::UpdateSetting("PrismExposure", 0.f);
  renodx::utils::settings::UpdateSetting("PrismSaturation", 1.f);
  renodx::utils::settings::UpdateSetting("PrismHighlightSaturation", 1.f);
  renodx::utils::settings::UpdateSetting("PrismBlowout", 0.f);
  renodx::utils::settings::UpdateSetting("PrismHighlightIntensity", 1.f);
  renodx::utils::settings::UpdateSetting("PrismHighlightDefinition", 1.f);
  renodx::utils::settings::UpdateSetting("PrismContrast", 1.075f);
  renodx::utils::settings::UpdateSetting("PrismShadowSoftness", 1.f);
  renodx::utils::settings::UpdateSetting("PrismShadowBrightness", 1.f);
  renodx::utils::settings::UpdateSetting("PrismDeepShadow", 0.f);
  renodx::utils::settings::UpdateSetting("PrismAnchorIn", 0.18f);
  renodx::utils::settings::UpdateSetting("PrismAnchorOut", 0.18f);
  renodx::utils::settings::UpdateSetting("GammaMode", 0.f);
  renodx::utils::settings::UpdateSetting("SwapChainCustomColorSpace", 0.f);
  renodx::utils::settings::UpdateSetting("ForceAnisotropy", 0.f);
  renodx::utils::settings::UpdateSetting("TextureSharpness", 0.f);
  renodx::utils::settings::UpdateSetting("ShadowResolution", 0.f);
  renodx::utils::settings::UpdateSetting("DynamicQuality", 0.f);
  renodx::utils::settings::UpdateSetting("LensFlares", 0.f);
  renodx::utils::settings::UpdateSetting("FXAAMode", 0.f);
  renodx::utils::settings::UpdateSetting("MSAAResolve", 0.f);
  renodx::utils::settings::UpdateSetting("ShadowFiltering", 0.f);
  renodx::utils::settings::UpdateSetting("AlphaToCoverage", 0.f);
  renodx::utils::settings::UpdateSetting("MotionBlur", 0.f);
  renodx::utils::settings::UpdateSetting("MotionBlurObject", 100.f);
  renodx::utils::settings::UpdateSetting("MotionBlurCamera", 0.f);
  renodx::utils::settings::UpdateSetting("MotionBlurStrength", 50.f);
  renodx::utils::settings::UpdateSetting("MotionBlurQuality", 2.f);
  renodx::utils::settings::UpdateSetting("BloomMode", 0.f);
}

constexpr float MAX_ANISOTROPY = 16.f;
bool logged_anisotropy = false;

bool OnCreateSampler(reshade::api::device* device, reshade::api::sampler_desc& desc) {
  if (deadrising_upscale::internal::creating_mip_clone) return false;
  const bool force_aniso = (force_anisotropy == 1.f);
  const float mip_lod_bias = -0.5f * texture_sharpness;
  if (!force_aniso && mip_lod_bias == 0.f) return false;
  const auto is_wrap = [](reshade::api::texture_address_mode mode) {
    return mode == reshade::api::texture_address_mode::wrap || mode == reshade::api::texture_address_mode::mirror;
  };
  if (!is_wrap(desc.address_u) && !is_wrap(desc.address_v)) return false;
  if (desc.filter != reshade::api::filter_mode::anisotropic && desc.filter != reshade::api::filter_mode::min_mag_mip_linear) return false;

  if (!logged_anisotropy) {
    logged_anisotropy = true;
    reshade::log::message(reshade::log::level::info,
                          std::format("deadrising: first upgraded sampler: filter={:#x} max_anisotropy={} address_u={} address_v={}",
                                      static_cast<uint32_t>(desc.filter), desc.max_anisotropy,
                                      static_cast<uint32_t>(desc.address_u), static_cast<uint32_t>(desc.address_v))
                              .c_str());
  }
  if (force_aniso) {
    desc.filter = reshade::api::filter_mode::anisotropic;
    desc.max_anisotropy = MAX_ANISOTROPY;
  }
  desc.mip_lod_bias = mip_lod_bias;
  return true;
}

struct MsaaResolveEntry {
  reshade::api::device* device = nullptr;
  reshade::api::resource destination = {0u};
  reshade::api::resource_view source_view = {0u};
  reshade::api::resource_view destination_view = {0u};
  std::array<float, 4> constants = {};
  renodx::utils::render::RenderPass pass;
  bool failed = false;

  MsaaResolveEntry() = default;
  MsaaResolveEntry(const MsaaResolveEntry&) = delete;
  MsaaResolveEntry& operator=(const MsaaResolveEntry&) = delete;

  ~MsaaResolveEntry() {
    pass.DestroyAll(device);
    if (source_view.handle != 0u) {
      device->destroy_resource_view(source_view);
    }
    if (destination_view.handle != 0u) {
      device->destroy_resource_view(destination_view);
    }
  }
};

// Keyed by the multisampled source resource handle.
renodx::utils::data::ParallelFlatHashMap<uint64_t, std::shared_ptr<MsaaResolveEntry>, std::shared_mutex> msaa_resolve_entries;

bool OnResolveTextureRegion(reshade::api::command_list* cmd_list,
                            reshade::api::resource source,
                            uint32_t source_subresource,
                            const reshade::api::subresource_box* source_box,
                            reshade::api::resource dest,
                            uint32_t dest_subresource,
                            uint32_t dest_x,
                            uint32_t dest_y,
                            uint32_t dest_z,
                            reshade::api::format format) {
  auto* device = cmd_list->get_device();
  if (device->get_api() != reshade::api::device_api::d3d11) return false;

  const auto source_desc = device->get_resource_desc(source);
  const auto dest_desc = device->get_resource_desc(dest);

  static bool logged_first_resolve = false;
  if (!std::exchange(logged_first_resolve, true)) {
    reshade::log::message(reshade::log::level::info,
                          std::format("deadrising: first resolve_texture_region: src format={:#x} samples={} size={}x{}, dst format={:#x} samples={} size={}x{}, mode={}",
                                      static_cast<uint32_t>(source_desc.texture.format), source_desc.texture.samples, source_desc.texture.width, source_desc.texture.height,
                                      static_cast<uint32_t>(dest_desc.texture.format), dest_desc.texture.samples, dest_desc.texture.width, dest_desc.texture.height,
                                      msaa_resolve)
                              .c_str());
  }

  if (msaa_resolve != 1.f) return false;
  if (source_box != nullptr || source_subresource != 0u || dest_subresource != 0u) return false;
  if (dest_x != 0u || dest_y != 0u || dest_z != 0u) return false;
  if (source_desc.type != reshade::api::resource_type::texture_2d || dest_desc.type != reshade::api::resource_type::texture_2d) return false;
  if (source_desc.texture.samples <= 1u || dest_desc.texture.samples != 1u) return false;
  if (source_desc.texture.width != dest_desc.texture.width || source_desc.texture.height != dest_desc.texture.height) return false;
  if (source_desc.texture.depth_or_layers != 1u || dest_desc.texture.depth_or_layers != 1u) return false;
  const auto is_float16 = [](reshade::api::format texture_format) {
    return texture_format == reshade::api::format::r16g16b16a16_float || texture_format == reshade::api::format::r16g16b16a16_typeless;
  };
  if (!is_float16(source_desc.texture.format) || !is_float16(dest_desc.texture.format)) return false;

  // Cloned (upgraded) resources would be read and written elsewhere; leave those to the resource upgrader.
  bool has_clone = false;
  for (const auto resource : {source, dest}) {
    renodx::utils::resource::GetResourceInfo(resource, [&has_clone](const renodx::utils::resource::ResourceInfo& info) {
      has_clone |= info.clone_enabled;
    });
  }
  if (has_clone) return false;

  std::shared_ptr<MsaaResolveEntry> entry;
  msaa_resolve_entries.if_contains(source.handle, [&entry](const auto& pair) { entry = pair.second; });
  if (entry != nullptr && entry->destination.handle != dest.handle) {
    msaa_resolve_entries.erase(source.handle);
    entry = nullptr;
  }

  if (entry == nullptr) {
    entry = std::make_shared<MsaaResolveEntry>();
    entry->device = device;
    entry->destination = dest;
    entry->constants = {static_cast<float>(source_desc.texture.samples), 0.f, 0.f, 0.f};

    const bool created_views =
        device->create_resource_view(source, reshade::api::resource_usage::shader_resource,
                                     reshade::api::resource_view_desc(reshade::api::resource_view_type::texture_2d_multisample, reshade::api::format::r16g16b16a16_float, 0, 1, 0, 1),
                                     &entry->source_view)
        && device->create_resource_view(dest, reshade::api::resource_usage::render_target,
                                        reshade::api::resource_view_desc(reshade::api::format::r16g16b16a16_float),
                                        &entry->destination_view);
    if (!created_views) {
      entry->failed = true;
      reshade::log::message(reshade::log::level::warning,
                            std::format("deadrising: MSAA resolve view creation failed (srv={}, rtv={}); using the game's resolve",
                                        entry->source_view.handle != 0u, entry->destination_view.handle != 0u)
                                .c_str());
    } else {
      auto& pass = entry->pass;
      pass.render_target_slots.views = {entry->destination_view};
      pass.render_target_slots.resources = {dest};
      pass.shader_resource_slots.views = {entry->source_view};
      pass.shader_resource_slots.resources = {source};
      pass.render_target_load_op = reshade::api::render_pass_load_op::discard;
      pass.pipeline_subobjects.vertex_shader = __swap_chain_proxy_vertex_shader_dx11;
      pass.pipeline_subobjects.pixel_shader = __msaa_resolve_dx11;
      pass.push_constants[{.slot = 0, .space = 0}] = std::span<const float>(entry->constants);
    }
    msaa_resolve_entries.insert_or_assign(source.handle, entry);
  }

  if (entry->failed) return false;
  if (!entry->pass.Render(cmd_list)) {
    entry->failed = true;
    reshade::log::message(reshade::log::level::warning, "deadrising: MSAA resolve pass failed (pipeline/layout creation); using the game's resolve");
    return false;
  }

  static bool logged_first_custom_resolve = false;
  if (!std::exchange(logged_first_custom_resolve, true)) {
    reshade::log::message(reshade::log::level::info,
                          std::format("deadrising: first HDR-aware MSAA resolve executed ({} samples)", source_desc.texture.samples).c_str());
  }
  return true;
}

bool OnCreateResource(reshade::api::device* device,
                      reshade::api::resource_desc& desc,
                      reshade::api::subresource_data* initial_data,
                      reshade::api::resource_usage initial_state) {
  deadrising_upscale::OnCreateResource(desc);
  const bool is_scene_format = desc.texture.format == reshade::api::format::r16g16b16a16_float || desc.texture.format == reshade::api::format::r16g16b16a16_typeless;
  if (desc.type == reshade::api::resource_type::texture_2d && is_scene_format && desc.texture.samples > 1u
      && (desc.usage & reshade::api::resource_usage::render_target) != 0) {
    deadrising_mv::NotifyMultisampledScene(desc.texture.samples);
  }
  if (msaa_resolve != 1.f || device->get_api() != reshade::api::device_api::d3d11) return false;
  if (desc.type != reshade::api::resource_type::texture_2d) return false;
  if (desc.texture.format != reshade::api::format::r16g16b16a16_float && desc.texture.format != reshade::api::format::r16g16b16a16_typeless) return false;

  const bool is_render_target = (desc.usage & reshade::api::resource_usage::render_target) != 0;
  const bool is_shader_resource = (desc.usage & reshade::api::resource_usage::shader_resource) != 0;
  const char* added = nullptr;
  if (desc.texture.samples > 1u) {
    if (!is_render_target || is_shader_resource) return false;
    desc.usage |= reshade::api::resource_usage::shader_resource;
    added = "shader_resource";
  } else {
    const bool is_depth = (desc.usage & reshade::api::resource_usage::depth_stencil) != 0;
    if (is_render_target || !is_shader_resource || is_depth) return false;
    // D3D11 rejects render-target binding on immutable textures.
    if ((desc.flags & reshade::api::resource_flags::immutable) != 0) return false;
    if (desc.heap != reshade::api::memory_heap::gpu_only && desc.heap != reshade::api::memory_heap::unknown) return false;
    desc.usage |= reshade::api::resource_usage::render_target;
    added = "render_target";
  }

  static bool logged_multisampled = false;
  static bool logged_single_sample = false;
  bool& logged = (desc.texture.samples > 1u ? logged_multisampled : logged_single_sample);
  if (!logged) {
    logged = true;
    reshade::log::message(reshade::log::level::info,
                          std::format("deadrising: create_resource added {} usage to RGBA16F texture {}x{} samples={}",
                                      added, desc.texture.width, desc.texture.height, desc.texture.samples)
                              .c_str());
  }
  return true;
}

void OnDestroyResource(reshade::api::device* device, reshade::api::resource resource) {
  std::vector<std::shared_ptr<MsaaResolveEntry>> removed;
  gtl::erase_if(msaa_resolve_entries, [&](auto& pair) {
    auto& [source_handle, entry] = pair;
    if (source_handle != resource.handle && entry->destination.handle != resource.handle) return false;
    removed.push_back(entry);
    return true;
  });
}

void OnDestroyDevice(reshade::api::device* device) {
  std::vector<std::shared_ptr<MsaaResolveEntry>> removed;
  gtl::erase_if(msaa_resolve_entries, [&](auto& pair) {
    auto& [source_handle, entry] = pair;
    if (entry->device != device) return false;
    removed.push_back(entry);
    return true;
  });
  deadrising_bloom_fft::OnDestroyDevice(device);
  deadrising_mv::OnFillDestroyDevice(device);
  deadrising_motion_blur::OnMotionBlurDestroyDevice(device);
  deadrising_upscale::OnMipBiasDestroyDevice(device);
  deadrising_upscale::OnUpscaleDestroyDevice(device);
  deadrising_mv::OnPairsDestroyDevice(device);
  deadrising_mv::OnDestroyDevice(device);
}

bool fired_peak_detection = false;

void OnPresent(reshade::api::command_queue* queue,
               reshade::api::swapchain* swapchain,
               const reshade::api::rect* source_rect,
               const reshade::api::rect* dest_rect,
               uint32_t dirty_rect_count,
               const reshade::api::rect* dirty_rects) {
  deadrising_mv::NoteBackBuffer(swapchain);
  deadrising_mv::OnPresent();
  // The upscaler settings also load without a change callback; only the effective mode and ratio matter. An upscaler counts only while it is
  // available (DLSS and FSR 2.2.1 are probed once here), so one that cannot run acts as Off: no scaling, jitter or motion vectors.
  deadrising_upscale::ProbeDlss(swapchain->get_device());
  deadrising_upscale::ProbeFsr2(swapchain->get_device());
  static std::pair<uint32_t, float> applied_upscale = {0, 1.f};
  const uint32_t upscale_mode = (UpscalerWorks() ? static_cast<uint32_t>(upscaler) : 0u);  // 0 off, 1 DLSS, 2 FSR 2.2.1: the setting values match deadrising_upscale::internal::UPSCALER_*
  deadrising_upscale::internal::upscale_sharpness_value.store(upscale_sharpness, std::memory_order_relaxed);
  deadrising_upscale::ReleaseInactiveUpscalers(upscale_mode);
  // Motion vectors run while an upscaler is active or the debug view is shown. Setting values load without a change callback, so the switch is applied here.
  static bool applied_motion_vectors = false;
  const bool wanted_motion_vectors = upscale_mode != 0 || mv_view != 0.f || shader_injection.custom_motion_blur_active != 0.f;
  if (std::exchange(applied_motion_vectors, wanted_motion_vectors) != wanted_motion_vectors) {
    deadrising_mv::SetEnabled(wanted_motion_vectors);
  }
  const std::pair<uint32_t, float> wanted_upscale = {upscale_mode, UPSCALE_RATIOS[std::clamp(static_cast<size_t>(upscale_quality), size_t{0}, UPSCALE_RATIOS.size() - 1)]};
  if (upscale_mode == 0) {
    if (applied_upscale.first != 0) {
      applied_upscale = {0, 1.f};
      deadrising_upscale::Configure(0, 1.f);
    }
  } else if (applied_upscale != wanted_upscale) {
    applied_upscale = wanted_upscale;
    deadrising_upscale::Configure(wanted_upscale.first, wanted_upscale.second);
  }
  deadrising_upscale::OnPresent();
  constexpr std::array<uint32_t, 3> shadow_sizes = {0, 4096, 8192};
  deadrising_exe_patches::Sync(shadow_sizes[std::clamp(static_cast<size_t>(shadow_resolution), size_t{0}, shadow_sizes.size() - 1)],
                               dynamic_quality == 1.f, lens_flares == 1.f);

  if (!fired_peak_detection) {
    // Retried every present: the first swapchain can be created before DXGI reports the HDR output.
    const auto peak = renodx::utils::swapchain::GetPeakNits(swapchain);
    if (!peak.has_value()) {
      static bool logged_unavailable = false;
      if (!logged_unavailable) {
        logged_unavailable = true;
        reshade::log::message(reshade::log::level::info, "deadrising: display peak unavailable yet, retrying");
      }
    } else {
      fired_peak_detection = true;
      reshade::log::message(reshade::log::level::info, std::format("deadrising: display peak {} nits", peak.value()).c_str());
      auto* setting = renodx::utils::settings::FindSetting("ToneMapPeakNits");
      if (setting != nullptr) {
        const bool at_old_default = setting->GetValue() == setting->default_value;
        setting->default_value = peak.value();
        if (at_old_default) {
          renodx::utils::settings::UpdateSetting("ToneMapPeakNits", peak.value());
        }
      }
    }
  }
}

bool initialized = false;

}  // namespace

extern "C" __declspec(dllexport) constexpr const char* NAME = "RenoDX - Dead Rising";
extern "C" __declspec(dllexport) constexpr const char* DESCRIPTION = "RenoDX for Dead Rising";

BOOL APIENTRY DllMain(HMODULE h_module, DWORD fdw_reason, LPVOID lpv_reserved) {
  switch (fdw_reason) {
    case DLL_PROCESS_ATTACH:
      if (!reshade::register_addon(h_module)) return FALSE;

      reshade::register_event<reshade::addon_event::present>(OnPresent);
      reshade::register_event<reshade::addon_event::draw>(deadrising_mv::OnDraw);
      reshade::register_event<reshade::addon_event::draw_indexed>(deadrising_mv::OnDrawIndexed);
      reshade::register_event<reshade::addon_event::map_buffer_region>(deadrising_mv::OnMapBufferRegion);
      reshade::register_event<reshade::addon_event::unmap_buffer_region>(deadrising_mv::OnUnmapBufferRegion);
      reshade::register_event<reshade::addon_event::push_descriptors>(deadrising_mv::OnPushDescriptors);
      reshade::register_event<reshade::addon_event::bind_pipeline>(deadrising_mv::OnBindPipeline);
      reshade::register_event<reshade::addon_event::bind_pipeline>(deadrising_upscale::OnBindPipeline);
      reshade::register_event<reshade::addon_event::bind_viewports>(deadrising_upscale::OnBindViewports);
      reshade::register_event<reshade::addon_event::push_descriptors>(deadrising_upscale::OnPushDescriptors);
      reshade::register_event<reshade::addon_event::map_buffer_region>(deadrising_upscale::OnMapBufferRegion);
      reshade::register_event<reshade::addon_event::unmap_buffer_region>(deadrising_upscale::OnUnmapBufferRegion);
      reshade::register_event<reshade::addon_event::bind_render_targets_and_depth_stencil>(deadrising_mv::OnBindRenderTargets);
      reshade::register_event<reshade::addon_event::destroy_resource_view>(deadrising_mv::OnDestroyResourceView);
      reshade::register_event<reshade::addon_event::init_pipeline>(deadrising_mv::OnInitPipeline);
      reshade::register_event<reshade::addon_event::destroy_pipeline>(deadrising_mv::OnDestroyPipeline);
      reshade::register_event<reshade::addon_event::create_sampler>(OnCreateSampler);
      reshade::register_event<reshade::addon_event::init_sampler>(deadrising_upscale::OnInitSampler);
      reshade::register_event<reshade::addon_event::destroy_sampler>(deadrising_upscale::OnDestroySampler);
      reshade::register_event<reshade::addon_event::push_descriptors>(deadrising_upscale::OnMipBiasPushDescriptors);
      reshade::register_event<reshade::addon_event::create_resource>(OnCreateResource);
      reshade::register_event<reshade::addon_event::resolve_texture_region>(OnResolveTextureRegion);
      reshade::register_event<reshade::addon_event::destroy_resource>(OnDestroyResource);
      reshade::register_event<reshade::addon_event::destroy_device>(OnDestroyDevice);

      if (!initialized) {
        settings_ui::open_sections_by_default = false;
        settings_ui::default_open_sections = {};

        // Settings removed from the UI: hard-set (game encodes gamma 2.2).
        shader_injection.color_grade_strength = 1.f;
        shader_injection.tone_map_hue_correction = 1.f;
        shader_injection.tone_map_hue_shift = 0.5f;
        shader_injection.tone_map_hue_processor = 0.f;
        shader_injection.tone_map_working_color_space = 0.f;
        shader_injection.tone_map_clamp_color_space = -1.f;
        shader_injection.tone_map_clamp_peak = -1.f;
        shader_injection.tone_map_per_channel = 0.f;
        shader_injection.gamma_correction = 1.f;
        shader_injection.intermediate_encoding = 2.f;
        // Swapchain decode must match the intermediate encoding; gamma correction would only double-darken the HUD.
        shader_injection.swap_chain_decoding = shader_injection.intermediate_encoding;
        shader_injection.swap_chain_gamma_correction = 0.f;
        shader_injection.intermediate_color_space = 0.f;

        renodx::mods::shader::force_pipeline_cloning = true;
        renodx::mods::shader::expected_constant_buffer_space = 50;
        renodx::mods::shader::expected_constant_buffer_index = 13;
        renodx::mods::shader::allow_multiple_push_constants = true;

        renodx::mods::swapchain::expected_constant_buffer_index = 13;
        renodx::mods::swapchain::expected_constant_buffer_space = 50;
        renodx::mods::swapchain::use_resource_cloning = true;
        renodx::mods::swapchain::swap_chain_proxy_shaders = {
            {
                reshade::api::device_api::d3d11,
                {
                    .vertex_shader = __swap_chain_proxy_vertex_shader_dx11,
                    .pixel_shader = __swap_chain_proxy_pixel_shader_dx11,
                },
            },
            {
                reshade::api::device_api::d3d12,
                {
                    .vertex_shader = __swap_chain_proxy_vertex_shader_dx12,
                    .pixel_shader = __swap_chain_proxy_pixel_shader_dx12,
                },
            },
        };

        // Settings removed from the UI: hard-set (borderless pair is a required black-screen fix).
        renodx::mods::swapchain::force_borderless = true;
        renodx::mods::swapchain::prevent_full_screen = true;
        renodx::mods::swapchain::SetUseHDR10(true);
        renodx::mods::swapchain::use_resize_buffer = false;
        renodx::mods::swapchain::use_device_proxy = false;
        renodx::mods::swapchain::set_color_space = true;
        shader_injection.swap_chain_encoding = 4.f;
        shader_injection.swap_chain_encoding_color_space = 1.f;
        shader_injection.swap_chain_clamp_color_space = 1.f;  // BT2020 (was setting value 2, parsed as value - 1)
        shader_injection.custom_flip_uv_y = 0.f;

        initialized = true;
      }

      break;
    case DLL_PROCESS_DETACH:
      reshade::unregister_event<reshade::addon_event::present>(OnPresent);
      reshade::unregister_event<reshade::addon_event::draw>(deadrising_mv::OnDraw);
      reshade::unregister_event<reshade::addon_event::draw_indexed>(deadrising_mv::OnDrawIndexed);
      reshade::unregister_event<reshade::addon_event::map_buffer_region>(deadrising_mv::OnMapBufferRegion);
      reshade::unregister_event<reshade::addon_event::unmap_buffer_region>(deadrising_mv::OnUnmapBufferRegion);
      reshade::unregister_event<reshade::addon_event::push_descriptors>(deadrising_mv::OnPushDescriptors);
      reshade::unregister_event<reshade::addon_event::bind_pipeline>(deadrising_mv::OnBindPipeline);
      reshade::unregister_event<reshade::addon_event::bind_pipeline>(deadrising_upscale::OnBindPipeline);
      reshade::unregister_event<reshade::addon_event::bind_viewports>(deadrising_upscale::OnBindViewports);
      reshade::unregister_event<reshade::addon_event::push_descriptors>(deadrising_upscale::OnPushDescriptors);
      reshade::unregister_event<reshade::addon_event::map_buffer_region>(deadrising_upscale::OnMapBufferRegion);
      reshade::unregister_event<reshade::addon_event::unmap_buffer_region>(deadrising_upscale::OnUnmapBufferRegion);
      reshade::unregister_event<reshade::addon_event::bind_render_targets_and_depth_stencil>(deadrising_mv::OnBindRenderTargets);
      reshade::unregister_event<reshade::addon_event::destroy_resource_view>(deadrising_mv::OnDestroyResourceView);
      reshade::unregister_event<reshade::addon_event::init_pipeline>(deadrising_mv::OnInitPipeline);
      reshade::unregister_event<reshade::addon_event::destroy_pipeline>(deadrising_mv::OnDestroyPipeline);
      reshade::unregister_event<reshade::addon_event::create_sampler>(OnCreateSampler);
      reshade::unregister_event<reshade::addon_event::init_sampler>(deadrising_upscale::OnInitSampler);
      reshade::unregister_event<reshade::addon_event::destroy_sampler>(deadrising_upscale::OnDestroySampler);
      reshade::unregister_event<reshade::addon_event::push_descriptors>(deadrising_upscale::OnMipBiasPushDescriptors);
      reshade::unregister_event<reshade::addon_event::create_resource>(OnCreateResource);
      reshade::unregister_event<reshade::addon_event::resolve_texture_region>(OnResolveTextureRegion);
      reshade::unregister_event<reshade::addon_event::destroy_resource>(OnDestroyResource);
      reshade::unregister_event<reshade::addon_event::destroy_device>(OnDestroyDevice);
      reshade::unregister_addon(h_module);
      break;
  }

  // RenderPass restores the game's render targets, viewports and pipelines from this snapshot after the FFT passes,
  // which run inside the bloom composite draw.
  renodx::utils::state::use_snapshot = true;
  renodx::utils::settings::Use(fdw_reason, &settings, &OnPresetOff);
  renodx::mods::swapchain::Use(fdw_reason, &shader_injection);
  if (fdw_reason == DLL_PROCESS_ATTACH) {
    // Ini-only restart A/B for the VS replacement cost: MvShadersAtLoad=0 under [renodx-deadrising-ui] skips the motion vector VS aliases.
    int mv_shaders_at_load = 1;
    reshade::get_config_value(nullptr, UI_CONFIG_SECTION, "MvShadersAtLoad", mv_shaders_at_load);
    if (mv_shaders_at_load == 0) {
      reshade::log::message(reshade::log::level::info,
                            "deadrising: mv MvShadersAtLoad=0: the motion vector VS replacements are not registered; the PS still declare TEXCOORD14/15 inputs, which stay unmatched");
    }
    const std::span<const StaticShader> mv_vs_tables = (mv_shaders_at_load != 0 ? std::span<const StaticShader>(MV_VS_ALIASES) : std::span<const StaticShader>());
    for (const auto& table : {mv_vs_tables, std::span<const StaticShader>(GENERATED_SHADERS)}) {
      for (const auto& shader : table) {
        custom_shaders.emplace(shader.hash, renodx::mods::shader::CreateCustomShader(shader.hash, shader.code));
      }
    }
  }
  renodx::mods::shader::Use(fdw_reason, custom_shaders, &shader_injection);

  return TRUE;
}
