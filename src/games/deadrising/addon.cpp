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
#include <chrono>
#include <format>
#include <memory>
#include <optional>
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
float bloom_radius = 0.875f;
float motion_blur_object = 1.f;
float motion_blur_camera = 0.f;
float motion_blur_exposure_seconds = 0.5f / 60.f;
float motion_blur_quality = 2.f;

// Display Output > Output Mode values.
constexpr float OUTPUT_MODE_AUTO = 0.f;
constexpr float OUTPUT_MODE_HDR = 2.f;
float output_mode = OUTPUT_MODE_AUTO;
// The effective output. Starts HDR (the swapchain is created as HDR10); the first present settles it.
bool output_hdr = true;
// Saved HDR choices. The shader values mirror them in HDR and are neutral in SDR (see ApplyOutputMode).
float tone_map_choice = 5.f;
float peak_nits = 1000.f;
float game_nits = 203.f;
float ui_nits = 203.f;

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
  deadrising_mv::OnFinalCopyDrawn(cmd_list, 0u);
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
    {0xF1F7941E, []() {
       auto shader = renodx::mods::shader::CreateCustomShader(0xF1F7941E, __0xF1F7941E);  // XfFilter FXAA: passes the input through while an upscaler works
       shader.on_draw = [](reshade::api::command_list*) {
         static bool logged_skip = false;
         const bool skip = deadrising_upscale::SizePatchActive();
         shader_injection.custom_fxaa_skip = skip ? 1.f : 0.f;
         if (skip && !std::exchange(logged_skip, true)) {
           reshade::log::message(reshade::log::level::info, "deadrising: FXAA pass (0xF1F7941E) replaced by a passthrough while an upscaler works");
         }
         return true;
       };
       return shader;
     }()},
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
float texture_sharpness = 1.f;
float msaa_resolve = 1.f;
float upscaler = 0.f;
float upscale_quality = 0.f;
float upscale_sharpness = 0.5f;

// Section titles, in panel order.
constexpr const char* UPSCALING_SECTION = "Upscaling";
constexpr const char* TONE_MAPPING_SECTION = "Tone Mapping";
constexpr const char* BLOOM_SECTION = "Bloom";
constexpr const char* IMAGE_QUALITY_SECTION = "Image Quality";
constexpr const char* MOTION_BLUR_SECTION = "Motion Blur";
constexpr const char* DISPLAY_OUTPUT_SECTION = "Display Output";
constexpr const char* ABOUT_SECTION = "About";

constexpr std::array<const char*, 7> SECTIONS = {UPSCALING_SECTION, TONE_MAPPING_SECTION, BLOOM_SECTION, IMAGE_QUALITY_SECTION, MOTION_BLUR_SECTION, DISPLAY_OUTPUT_SECTION, ABOUT_SECTION};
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
constexpr std::array<const char*, 5> UPSCALE_QUALITY_NAMES = {"Native AA", "Quality", "Balanced", "Performance", "Ultra Performance"};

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
      int open = (SECTIONS[i] == UPSCALING_SECTION ? 1 : 0);  // Upscaling starts open until the user changes it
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
    // Title. Also persists the section open/closed state (see SyncSectionStates).
    new settings_ui::Setting{
        .value_type = settings_ui::SettingValueType::CUSTOM,
        .label = "RenoDX for Dead Rising Made By Ostad Gaming",
        .on_draw = []() {
          SyncSectionStates("RenoDX for Dead Rising Made By Ostad Gaming");
          ImGui::PushStyleColor(ImGuiCol_Text, IM_COL32(0x54, 0xB4, 0xCC, 255));
          ImGui::TextUnformatted("RenoDX for Dead Rising");
          ImGui::PopStyleColor();
          ImGui::SameLine();
          ImGui::PushStyleColor(ImGuiCol_Text, ui::WithAlpha(ui::OFF_WHITE, 0.55f));
          ImGui::TextUnformatted("by Ostad Gaming");
          ImGui::PopStyleColor();
          ImGui::Spacing();
          return false;
        },
        .is_sticky = true,
    },

    // Upscaling
    SectionHeader(UPSCALING_SECTION, "Renders the 3D scene at a lower resolution and rebuilds it at full size. Faster, with a sharper result than a plain resolution drop."),
    new settings_ui::Setting{
        .value_type = settings_ui::SettingValueType::CUSTOM,
        .label = "##Upscaler status",
        .section = UPSCALING_SECTION,
        .on_draw = []() {
          std::string reason;
          const bool is_dlss = upscaler == UPSCALER_DLSS_CHOICE;
          if (upscaler == UPSCALER_OFF) {
            ImGui::PushStyleColor(ImGuiCol_Text, ui::WithAlpha(ui::OFF_WHITE, 0.55f));
            ImGui::TextUnformatted("Off: native rendering");
            ImGui::PopStyleColor();
          } else if (!UpscalerWorks()) {
            if (is_dlss) {
              deadrising_upscale::DlssAvailable(&reason);
            } else {
              deadrising_upscale::Fsr2Available(&reason);
            }
            ImGui::PushStyleColor(ImGuiCol_Text, IM_COL32(255, 115, 90, 255));
            ImGui::TextWrapped("%s unavailable: %s", is_dlss ? "DLSS" : "FSR 2.2.1", reason.c_str());
            ImGui::PopStyleColor();
          } else {
            const auto screen = deadrising_upscale::CurrentScreenSize();
            const auto render = deadrising_upscale::CurrentRenderSize();
            const char* quality = UPSCALE_QUALITY_NAMES[std::clamp(static_cast<size_t>(upscale_quality), size_t{0}, UPSCALE_QUALITY_NAMES.size() - 1)];
            ImGui::PushStyleColor(ImGuiCol_Text, IM_COL32(110, 220, 130, 255));
            if (render.width == screen.width && render.height == screen.height) {
              ImGui::TextWrapped("%s \xC2\xB7 %s \xC2\xB7 %u\xC3\x97%u", is_dlss ? "DLSS" : "FSR 2.2.1", quality, screen.width, screen.height);
            } else {
              ImGui::TextWrapped("%s \xC2\xB7 %s \xC2\xB7 %u\xC3\x97%u upscaled to %u\xC3\x97%u", is_dlss ? "DLSS" : "FSR 2.2.1", quality, render.width,
                                 render.height, screen.width, screen.height);
            }
            ImGui::PopStyleColor();
          }
          ImGui::Spacing();
          return false;
        },
    },
    new settings_ui::Setting{
        .key = "Upscaler",
        .binding = &upscaler,
        .value_type = settings_ui::SettingValueType::INTEGER,
        .default_value = 0.f,
        .can_reset = true,
        .label = "Upscaler",
        .section = UPSCALING_SECTION,
        .tooltip = "Chooses how the game is upscaled. DLSS needs an NVIDIA RTX graphics card and nvngx_dlss.dll next to the game executable. "
                   "FSR 2.2.1 works on any graphics card. If the chosen upscaler cannot run, the reason is shown above and the picture is not scaled.\n"
                   "Default: Off",
        .labels = {"Off", "DLSS", "FSR 2.2.1"},
    },
    new settings_ui::Setting{
        .key = "UpscaleQuality",
        .binding = &upscale_quality,
        .value_type = settings_ui::SettingValueType::INTEGER,
        .default_value = 0.f,
        .can_reset = true,
        .label = "Quality",
        .section = UPSCALING_SECTION,
        .tooltip = "How much lower the 3D scene is rendered before upscaling. Higher numbers run faster but look softer. "
                   "Native AA keeps full resolution and only adds the upscaler's anti-aliasing.\n"
                   "Default: Native AA",
        .labels = {"Native AA (1.0x)", "Quality (1.5x)", "Balanced (1.7x)", "Performance (2.0x)", "Ultra Performance (3.0x)"},
        .is_enabled = UpscalerWorks,
    },
    new settings_ui::Setting{
        .key = "UpscaleSharpness",
        .binding = &upscale_sharpness,
        .default_value = 0.5f,
        .can_reset = true,
        .label = "FSR Sharpness",
        .section = UPSCALING_SECTION,
        .tooltip = "Sharpening applied after FSR upscaling. DLSS does not use this setting.\n"
                   "Default: 0.50",
        .min = 0.f,
        .max = 1.f,
        .format = "%.2f",
        .is_enabled = []() { return upscaler == UPSCALER_FSR_CHOICE && UpscalerWorks(); },
        .is_visible = []() { return upscaler != UPSCALER_DLSS_CHOICE; },
    },

    // Tone Mapping
    SectionHeader(TONE_MAPPING_SECTION, "HDR brightness and how the game's colors are mapped to your display."),
    new settings_ui::Setting{
        .key = "ToneMapType",
        .binding = &tone_map_choice,
        .value_type = settings_ui::SettingValueType::INTEGER,
        .default_value = 1.f,
        .can_reset = true,
        .label = "Tone Mapper",
        .section = TONE_MAPPING_SECTION,
        .tooltip = "Vanilla keeps the game's original look. PRISM converts the picture to HDR and uses the brightness settings below. HDR output only.\n"
                   "Default: PRISM",
        .labels = {"Vanilla", "PRISM"},
        .parse = [](float value) {
          return value == 0.f ? 0.f : 5.f;  // PRISM is shader value 5; old saved indices 1-4 map to PRISM
        },
        .is_enabled = []() { return output_hdr; },
    },
    new settings_ui::Setting{
        .key = "ToneMapPeakNits",
        .binding = &peak_nits,
        .default_value = 1000.f,
        .can_reset = true,
        .label = "Peak Brightness",
        .section = TONE_MAPPING_SECTION,
        .tooltip = "The brightest white your display can show, in nits. Set automatically from Windows' HDR information.\n"
                   "Default: your display's peak brightness",
        .min = 48.f,
        .max = 4000.f,
        .is_enabled = []() { return output_hdr && tone_map_choice != 0.f; },
    },
    new settings_ui::Setting{
        .key = "ToneMapGameNits",
        .binding = &game_nits,
        .default_value = 203.f,
        .label = "Game Brightness",
        .section = TONE_MAPPING_SECTION,
        .tooltip = "How bright the game's white is, in nits. Raise it for a brighter overall picture.\n"
                   "Default: 203",
        .min = 48.f,
        .max = 500.f,
        .is_enabled = []() { return output_hdr && tone_map_choice != 0.f; },
    },
    new settings_ui::Setting{
        .key = "ToneMapUINits",
        .binding = &ui_nits,
        .default_value = 203.f,
        .label = "Interface Brightness",
        .section = TONE_MAPPING_SECTION,
        .tooltip = "How bright menus and the on-screen HUD are, in nits.\n"
                   "Default: 203",
        .min = 48.f,
        .max = 500.f,
        .is_enabled = []() { return output_hdr && tone_map_choice != 0.f; },
    },
    new settings_ui::Setting{
        .key = "GammaMode",
        .binding = &shader_injection.custom_gamma_mode,
        .value_type = settings_ui::SettingValueType::INTEGER,
        .default_value = 1.f,
        .label = "Gamma",
        .section = TONE_MAPPING_SECTION,
        .tooltip = "PC uses the standard gamma of 2.2. Xbox 360 uses the console's darker gamma of about 2.5, with deeper blacks.\n"
                   "Default: Xbox 360",
        .labels = {"PC", "Xbox 360"},
    },

    // Bloom
    SectionHeader(BLOOM_SECTION, "The soft glow around bright lights."),
    new settings_ui::Setting{
        .key = "BloomMode",
        .binding = &shader_injection.custom_bloom_type,
        .value_type = settings_ui::SettingValueType::INTEGER,
        .default_value = 2.f,
        .can_reset = true,
        .label = "Bloom Mode",
        .section = BLOOM_SECTION,
        .tooltip = "Game uses the game's own bloom. Vanilla+ keeps the same glow without washed-out highlights. "
                   "FFT replaces the bloom, star and ghost lens flares with a realistic camera-style glare.\n"
                   "Default: FFT",
        .labels = {"Game", "Vanilla+", "FFT"},
    },
    new settings_ui::Setting{
        .key = "BloomStrength",
        .binding = &shader_injection.custom_bloom_strength,
        .default_value = 75.f,
        .label = "Bloom Strength",
        .section = BLOOM_SECTION,
        .tooltip = "How strong the glow is.\n"
                   "Default: 75",
        .parse = [](float value) { return 0.2f * (value / 100.f) * (value / 100.f); },
        .is_visible = []() { return shader_injection.custom_bloom_type == 2.f; },
    },
    new settings_ui::Setting{
        .key = "BloomRadius",
        .binding = &bloom_radius,
        .default_value = 25.f,
        .label = "Bloom Radius",
        .section = BLOOM_SECTION,
        .tooltip = "How far the glow spreads around bright lights.\n"
                   "Default: 25",
        .parse = [](float value) { return 0.5f + value * 0.015f; },
        .is_visible = []() { return shader_injection.custom_bloom_type == 2.f; },
    },

    // Image Quality
    SectionHeader(IMAGE_QUALITY_SECTION, "Texture, shadow and anti-aliasing quality. Hover a setting for details."),
    new settings_ui::Setting{
        .key = "ForceAnisotropy",
        .binding = &force_anisotropy,
        .value_type = settings_ui::SettingValueType::INTEGER,
        .default_value = 1.f,
        .label = "Anisotropic Filtering",
        .section = IMAGE_QUALITY_SECTION,
        .tooltip = "Keeps textures sharp on surfaces seen at a steep angle, such as roads and floors. Needs a game restart.\n"
                   "Default: 16x",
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
        .tooltip = "Keeps textures sharper at a distance. Higher settings can add a little shimmer. Needs a game restart.\n"
                   "Default: Sharp",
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
        .tooltip = "Detail of the game's shadows. Game uses the in-game Shadow Quality option. 4096 and 8192 replace it whenever shadows are on. "
                   "8192 uses much more video memory.\n"
                   "Default: 4096",
        .labels = {"Game", "4096", "8192"},
    },
    new settings_ui::Setting{
        .key = "ShadowFiltering",
        .binding = &shader_injection.custom_shadow_quality,
        .value_type = settings_ui::SettingValueType::INTEGER,
        .default_value = 1.f,
        .can_reset = true,
        .label = "Shadow Softness",
        .section = IMAGE_QUALITY_SECTION,
        .tooltip = "Smooths the edges of shadows. Soft uses the game's wider filter everywhere. Softer is smoother still.\n"
                   "Default: Soft",
        .labels = {"Game", "Soft", "Softer"},
    },
    new settings_ui::Setting{
        .key = "DynamicQuality",
        .binding = &dynamic_quality,
        .value_type = settings_ui::SettingValueType::INTEGER,
        .default_value = 1.f,
        .can_reset = true,
        .label = "Dynamic Quality",
        .section = IMAGE_QUALITY_SECTION,
        .tooltip = "The game normally lowers bloom and distant detail when the frame rate drops. Always Full keeps full quality.\n"
                   "Default: Always Full",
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
        .tooltip = "Star + Ghost turns on the game's star and ghost lens flares in scenes where they are normally off.\n"
                   "Default: Game",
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
        .tooltip = "Edge smoothing used when the game's anti-aliasing option is set to FXAA. Improved searches further along edges for a cleaner result.\n"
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
        .tooltip = "Edge smoothing used when the game's anti-aliasing option is set to MSAA. HDR-Aware stops very bright highlights from showing jagged edges. HDR output only: SDR always uses the game's resolve.\n"
                   "Default: HDR-Aware",
        .labels = {"Game", "HDR-Aware"},
        .is_enabled = []() { return output_hdr; },
    },
    new settings_ui::Setting{
        .key = "AlphaToCoverage",
        .binding = &shader_injection.custom_alpha_coverage,
        .value_type = settings_ui::SettingValueType::INTEGER,
        .default_value = 1.f,
        .can_reset = true,
        .label = "Alpha To Coverage",
        .section = IMAGE_QUALITY_SECTION,
        .tooltip = "Smooths the edges of cut-out surfaces such as fences and foliage. Only applies when the game's anti-aliasing option is set to MSAA.\n"
                   "Default: Smooth",
        .labels = {"Game", "Smooth"},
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
    SectionHeader(DISPLAY_OUTPUT_SECTION, "SDR or HDR output and the color space of the picture sent to your display."),
    new settings_ui::Setting{
        .key = "OutputMode",
        .binding = &output_mode,
        .value_type = settings_ui::SettingValueType::INTEGER,
        .default_value = OUTPUT_MODE_AUTO,
        .can_reset = true,
        .label = "Output Mode",
        .section = DISPLAY_OUTPUT_SECTION,
        .tooltip = "Auto uses HDR when Windows reports an HDR display and SDR otherwise. SDR gives the game's original image: the HDR tone mapping, brightness settings "
                   "and HDR-specific fixes are off. Changes apply immediately.\n"
                   "Default: Auto",
        .labels = {"Auto", "SDR", "HDR"},
    },
    new settings_ui::Setting{
        .key = "SwapChainCustomColorSpace",
        .binding = &shader_injection.swap_chain_custom_color_space,
        .value_type = settings_ui::SettingValueType::INTEGER,
        .default_value = 0.f,
        .label = "Color Space",
        .section = DISPLAY_OUTPUT_SECTION,
        .tooltip = "Matches the colors of an older display type."
                   "\nOff: standard colors (BT.709, D65 white)."
                   "\nJPN Modern: BT.709 with the warmer D93 white used in Japan."
                   "\nUS CRT: NTSC-U television (BT.601)."
                   "\nJPN CRT: NTSC-J television (BT.601 with D93 white)."
                   "\nDefault: Off",
        .labels = {"Off", "JPN Modern", "US CRT", "JPN CRT"},
    },

    // About
    SectionHeader(ABOUT_SECTION, "Credits and community."),
    new settings_ui::Setting{
        .value_type = settings_ui::SettingValueType::TEXT,
        .label = "Unofficial community HDR mod built with RenoDX by Carlos Lopez (clshortfuse) and contributors. Not affiliated with Capcom.",
        .section = ABOUT_SECTION,
    },
    new settings_ui::Setting{
        .value_type = settings_ui::SettingValueType::CUSTOM,
        .label = "Ko-fi",
        .section = ABOUT_SECTION,
        .on_draw = []() {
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
    },
    new settings_ui::Setting{
        .value_type = settings_ui::SettingValueType::BUTTON,
        .label = "RenoDX Discord",
        .section = ABOUT_SECTION,
        .tooltip = "Opens the RenoDX Discord server.",
        .tint = ui::TINT_LINK,
        .on_change = []() { renodx::utils::platform::LaunchURL("https://discord.gg/f26DgNxcx"); },
    },
    new settings_ui::Setting{
        .value_type = settings_ui::SettingValueType::BUTTON,
        .label = "Reset All",
        .section = ABOUT_SECTION,
        .tooltip = "Restores every setting in this panel to its default value.",
        .tint = ui::TINT_RESET,
        .on_change = []() { settings_ui::ResetSettings(); },
    },
};

void OnPresetOff() {
  renodx::utils::settings::UpdateSetting("OutputMode", OUTPUT_MODE_AUTO);
  renodx::utils::settings::UpdateSetting("ToneMapType", 0.f);
  renodx::utils::settings::UpdateSetting("ToneMapGameNits", 203.f);
  renodx::utils::settings::UpdateSetting("ToneMapUINits", 203.f);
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

  if (msaa_resolve != 1.f || !output_hdr) return false;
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
  } else if (desc.type == reshade::api::resource_type::texture_2d && is_scene_format && desc.texture.samples == 1u
             && (desc.usage & reshade::api::resource_usage::render_target) != 0 && deadrising_exe_patches::msaa_forced.load(std::memory_order_relaxed)) {
    deadrising_mv::ClearMultisampledScene();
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

// Applies the effective output (Auto/SDR/HDR) every present: injected values, swapchain color space and the effective tone mapper.
// SDR: sRGB swapchain (still RGB10A2, so switching stays live), 2.2 encode that undoes the 2.2 decode, 709 clamp, no tone mapper, unit nits.
// Queries DXGI directly (avoiding GetPeakNits's per-call SDR debug log) at most once per second while Auto or peak detection needs it.
void ApplyOutputMode(reshade::api::swapchain* swapchain) {
  static bool display_hdr = false;
  static std::optional<float> display_peak_nits = std::nullopt;
  static bool queried_once = false;
  static auto last_display_check = std::chrono::steady_clock::time_point{};
  static reshade::api::swapchain* checked_swapchain = nullptr;

  const bool need_display_check = (output_mode == OUTPUT_MODE_AUTO)
                                  || (output_mode == OUTPUT_MODE_HDR && !fired_peak_detection);
  const auto now = std::chrono::steady_clock::now();
  if (need_display_check
      && (!queried_once || checked_swapchain != swapchain || (now - last_display_check) >= std::chrono::seconds(1))) {
    queried_once = true;
    checked_swapchain = swapchain;
    last_display_check = now;

    display_hdr = false;
    display_peak_nits = std::nullopt;
    if (renodx::utils::swapchain::IsDXGI(swapchain)) {
      if (const auto output_desc = renodx::utils::swapchain::GetDirectXOutputDesc1(swapchain); output_desc.has_value()) {
        if (output_desc->ColorSpace == DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020
            || output_desc->ColorSpace == DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709) {
          display_hdr = true;
          display_peak_nits = output_desc->MaxLuminance;
        }
      }
    }
  }

  const bool wanted_hdr = output_mode == OUTPUT_MODE_HDR || (output_mode == OUTPUT_MODE_AUTO && display_hdr);
  static bool logged_mode = false;
  if (std::exchange(output_hdr, wanted_hdr) != wanted_hdr || !std::exchange(logged_mode, true)) {
    reshade::log::message(reshade::log::level::info,
                          std::format("deadrising: output {} (mode {}, display HDR {})", (wanted_hdr ? "HDR" : "SDR"), output_mode, display_hdr).c_str());
  }

  if (!fired_peak_detection) {
    if (display_peak_nits.has_value()) {
      fired_peak_detection = true;
      reshade::log::message(reshade::log::level::info,
                            std::format("deadrising: display peak {} nits", display_peak_nits.value()).c_str());
      if (auto* setting = renodx::utils::settings::FindSetting("ToneMapPeakNits"); setting != nullptr) {
        const bool at_old_default = setting->GetValue() == setting->default_value;
        setting->default_value = display_peak_nits.value();
        if (at_old_default) {
          renodx::utils::settings::UpdateSetting("ToneMapPeakNits", display_peak_nits.value());
        }
      }
    } else if (wanted_hdr) {
      static bool logged_unavailable = false;
      if (!logged_unavailable) {
        logged_unavailable = true;
        reshade::log::message(reshade::log::level::info, "deadrising: display peak unavailable yet, retrying");
      }
    }
  }

  shader_injection.tone_map_type = (wanted_hdr ? tone_map_choice : 0.f);
  shader_injection.peak_white_nits = (wanted_hdr ? peak_nits : 1.f);
  shader_injection.diffuse_white_nits = (wanted_hdr ? game_nits : 1.f);
  shader_injection.graphics_white_nits = (wanted_hdr ? ui_nits : 1.f);
  shader_injection.swap_chain_encoding = (wanted_hdr ? 4.f : 2.f);  // PQ or gamma 2.2
  shader_injection.swap_chain_encoding_color_space = (wanted_hdr ? 1.f : 0.f);  // BT.2020 or BT.709
  shader_injection.swap_chain_clamp_color_space = (wanted_hdr ? 1.f : 0.f);

  const auto wanted_color_space = (wanted_hdr ? reshade::api::color_space::hdr10_st2084 : reshade::api::color_space::srgb_nonlinear);
  renodx::mods::swapchain::target_color_space = wanted_color_space;  // later resizes and swapchain inits use it too
  auto* data = renodx::utils::data::Get<renodx::mods::swapchain::DeviceData>(swapchain->get_device());
  if (data == nullptr || !data->upgraded_swapchains.contains(swapchain)) return;
  static reshade::api::swapchain* applied_swapchain = nullptr;
  static reshade::api::color_space applied_color_space = reshade::api::color_space::unknown;
  if (std::exchange(applied_swapchain, swapchain) != swapchain || std::exchange(applied_color_space, wanted_color_space) != wanted_color_space) {
    renodx::utils::swapchain::ChangeColorSpace(swapchain, wanted_color_space);
  }
}

void OnPresent(reshade::api::command_queue* queue,
               reshade::api::swapchain* swapchain,
               const reshade::api::rect* source_rect,
               const reshade::api::rect* dest_rect,
               uint32_t dirty_rect_count,
               const reshade::api::rect* dirty_rects) {
  deadrising_mv::NoteBackBuffer(swapchain);
  deadrising_mv::OnPresent();
  ApplyOutputMode(swapchain);
  // The upscaler settings also load without a change callback; only the effective mode and ratio matter. An upscaler counts only while it is
  // available (DLSS and FSR 2.2.1 are probed once here), so one that cannot run acts as Off: no scaling, jitter or motion vectors.
  deadrising_upscale::ProbeDlss(swapchain->get_device());
  deadrising_upscale::ProbeFsr2(swapchain->get_device());
  static std::pair<uint32_t, float> applied_upscale = {0, 1.f};
  const uint32_t upscale_mode = (UpscalerWorks() ? static_cast<uint32_t>(upscaler) : 0u);  // 0 off, 1 DLSS, 2 FSR 2.2.1: the setting values match deadrising_upscale::internal::UPSCALER_*
  deadrising_upscale::internal::upscale_sharpness_value.store(upscale_sharpness, std::memory_order_relaxed);
  deadrising_upscale::ReleaseInactiveUpscalers(upscale_mode);
  // Motion vectors run only while an upscaler is working. Setting values load without a change callback, so the switch is applied here.
  static bool applied_motion_vectors = false;
  const bool wanted_motion_vectors = upscale_mode != 0 || shader_injection.custom_motion_blur_active != 0.f;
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
  deadrising_exe_patches::SyncAntiAliasing(upscale_mode != 0);
  constexpr std::array<uint32_t, 3> shadow_sizes = {0, 4096, 8192};
  deadrising_exe_patches::Sync(shadow_sizes[std::clamp(static_cast<size_t>(shadow_resolution), size_t{0}, shadow_sizes.size() - 1)],
                               dynamic_quality == 1.f, lens_flares == 1.f);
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

        // Settings removed from the UI: PRISM grading stays at its former defaults.
        shader_injection.prism_exposure = 0.f;
        shader_injection.prism_saturation = 1.f;
        shader_injection.prism_highlight_saturation = 1.f;
        shader_injection.prism_blowout = 0.f;
        shader_injection.prism_highlight_intensity = 1.f;
        shader_injection.prism_highlight_definition = 1.f;
        shader_injection.prism_contrast = 1.075f;
        shader_injection.prism_shadow_softness = 1.f;
        shader_injection.prism_shadow_brightness = 1.f;
        shader_injection.prism_deep_shadow = 0.f;
        shader_injection.prism_anchor_in = 0.18f;
        shader_injection.prism_anchor_out = 0.18f;
        shader_injection.prism_shoulder = 0.f;
        shader_injection.prism_compression = 5.f;
        shader_injection.prism_white_clip = 100.f;
        shader_injection.prism_contrast_mode = 0.f;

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
