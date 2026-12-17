/*
 * Copyright (C) 2024 Carlos Lopez
 * SPDX-License-Identifier: MIT
 */

#define ImTextureID ImU64

#define RENODX_MODS_SWAPCHAIN_VERSION 2

#include <dxgi1_6.h>
#include <wrl/client.h>

#include <deps/imgui/imgui.h>
#include <include/reshade.hpp>

#include <array>
#include <format>
#include <optional>
#include <string>
#include <unordered_set>
#include <atomic>
#include <shared_mutex>
#include <unordered_map>

#include <embed/shaders.h>

#include "../../mods/shader.hpp"
#include "../../mods/swapchain.hpp"
#include "../../utils/platform.hpp"
#include "../../utils/random.hpp"
#include "../../utils/settings.hpp"
#include "../../utils/swapchain.hpp"
#include "./ffx_dlss.hpp"
#include "./shared.h"
#include "./spec_constants.hpp"
#include "./ui.hpp"
#include "./vk_ngx.hpp"

#pragma comment(lib, "dxgi.lib")

namespace {

namespace ui = poptrilogy_ui;
namespace settings_ui = renodx::utils::settings;

renodx::mods::shader::CustomShaders custom_shaders = {__ALL_CUSTOM_SHADERS};

ShaderInjectData shader_injection;

float ambient_occlusion_mode = 1.f;
float upscaler_mode = 1.f;

constexpr const char* TONE_MAPPING_SECTION = "Tone Mapping";
constexpr const char* HUE_CORRECTION_SECTION = "Hue Correction";
constexpr const char* COLOR_GRADING_SECTION = "Color Grading";
constexpr const char* UPSCALING_AO_SECTION = "Upscaling & AO";
constexpr const char* EFFECTS_SECTION = "Effects";
constexpr const char* FMV_SECTION = "FMV";
constexpr const char* ABOUT_SECTION = "About";

constexpr std::array<const char*, 7> SECTIONS = {TONE_MAPPING_SECTION, HUE_CORRECTION_SECTION, COLOR_GRADING_SECTION, UPSCALING_AO_SECTION, EFFECTS_SECTION, FMV_SECTION, ABOUT_SECTION};
constexpr const char* UI_CONFIG_SECTION = "renodx-poptrilogy-ui";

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
      int open = 1;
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

settings_ui::Setting* SetupNote(const char* section, const char* for_setting, const char* text) {
  return new settings_ui::Setting{
      .value_type = settings_ui::SettingValueType::CUSTOM,
      .label = std::format("##{} {} note", section, for_setting),
      .section = section,
      .on_draw = [text]() { return ui::DrawNote(text); },
  };
}

settings_ui::Settings settings = {
    new settings_ui::Setting{
        .value_type = settings_ui::SettingValueType::TEXT,
        .label = "RenoDX for Prince of Persia: The Sands of Time Trilogy Made By Ostad Gaming",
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

    SectionHeader(TONE_MAPPING_SECTION, "Display range and brightness."),
    new renodx::utils::settings::Setting{
        .key = "ToneMapPeakNits",
        .binding = &shader_injection.peak_white_nits,
        .default_value = 1000.f,
        .label = "Peak Brightness",
        .section = TONE_MAPPING_SECTION,
        .tooltip = "Sets the value of peak white in nits. Reset restores the peak Windows reports for this display.",
        .min = 48.f,
        .max = 4000.f,
    },
    new renodx::utils::settings::Setting{
        .key = "ToneMapShoulderStrength",
        .binding = &shader_injection.tone_map_shoulder_strength,
        .default_value = 1.f,
        .can_reset = true,
        .label = "Shoulder Strength",
        .section = TONE_MAPPING_SECTION,
        .tooltip = "How strongly highlights above paper white are compressed toward peak brightness. Lower values stay closer to the original brightness; higher values compress earlier for a softer, flatter top end.",
        .min = 0.6f,
        .max = 3.f,
        .format = "%.2f",
    },
    new renodx::utils::settings::Setting{
        .key = "ToneMapGameNits",
        .binding = &shader_injection.diffuse_white_nits,
        .default_value = 203.f,
        .label = "Game Brightness",
        .section = TONE_MAPPING_SECTION,
        .tooltip = "Sets the value of 100% white in nits",
        .min = 48.f,
        .max = 500.f,
    },
    new renodx::utils::settings::Setting{
        .key = "ToneMapUINits",
        .binding = &shader_injection.graphics_white_nits,
        .default_value = 203.f,
        .label = "UI Brightness",
        .section = TONE_MAPPING_SECTION,
        .tooltip = "Scales HUD and menu text brightness relative to Game Brightness (equal values leave the UI unchanged).",
        .min = 48.f,
        .max = 500.f,
    },
    new renodx::utils::settings::Setting{
        .key = "ToneMapGammaCorrection",
        .binding = &shader_injection.gamma_correction,
        .value_type = renodx::utils::settings::SettingValueType::INTEGER,
        .default_value = 1.f,
        .label = "Gamma Correction",
        .section = TONE_MAPPING_SECTION,
        .tooltip = "Emulates a display EOTF",
        .labels = {"sRGB", "2.2", "2.4"},
    },
    SectionHeader(HUE_CORRECTION_SECTION, "Keeps bright colors from shifting or blowing out."),
    new renodx::utils::settings::Setting{
        .key = "ToneMapHueProcessor",
        .binding = &shader_injection.hue_processor,
        .value_type = renodx::utils::settings::SettingValueType::INTEGER,
        .default_value = 1.f,
        .label = "Hue Processor",
        .section = HUE_CORRECTION_SECTION,
        .tooltip = "Color space used for hue and blowout correction.",
        .labels = {"OKLab", "ICtCp", "darktable UCS"},
    },
    new renodx::utils::settings::Setting{
        .key = "ToneMapHueCorrection",
        .binding = &shader_injection.hue_correction,
        .default_value = 50.f,
        .label = "Hue Correction",
        .section = HUE_CORRECTION_SECTION,
        .tooltip = "Matches highlight hue to the original game's clipped look.",
        .max = 100.f,
        .parse = [](float value) { return value * 0.01f; },
    },
    new renodx::utils::settings::Setting{
        .key = "ToneMapBlowout",
        .binding = &shader_injection.blowout,
        .default_value = 50.f,
        .label = "Blowout",
        .section = HUE_CORRECTION_SECTION,
        .tooltip = "Desaturates highlights toward white like the original game. 0 keeps fully saturated HDR highlights.",
        .max = 100.f,
        .parse = [](float value) { return value * 0.01f; },
    },
    SectionHeader(COLOR_GRADING_SECTION, "Exposure, contrast and color."),
    new renodx::utils::settings::Setting{
        .key = "ColorGradeExposure",
        .binding = &shader_injection.grade_exposure,
        .default_value = 1.f,
        .label = "Exposure",
        .section = COLOR_GRADING_SECTION,
        .max = 2.f,
        .format = "%.2f",
    },
    new renodx::utils::settings::Setting{
        .key = "ColorGradeHighlights",
        .binding = &shader_injection.grade_highlights,
        .default_value = 50.f,
        .label = "Highlights",
        .section = COLOR_GRADING_SECTION,
        .max = 100.f,
        .parse = [](float value) { return value * 0.02f; },
    },
    new renodx::utils::settings::Setting{
        .key = "ColorGradeShadows",
        .binding = &shader_injection.grade_shadows,
        .default_value = 50.f,
        .label = "Shadows",
        .section = COLOR_GRADING_SECTION,
        .max = 100.f,
        .parse = [](float value) { return value * 0.02f; },
    },
    new renodx::utils::settings::Setting{
        .key = "ColorGradeContrast",
        .binding = &shader_injection.grade_contrast,
        .default_value = 50.f,
        .label = "Contrast",
        .section = COLOR_GRADING_SECTION,
        .max = 100.f,
        .parse = [](float value) { return value * 0.02f; },
    },
    new renodx::utils::settings::Setting{
        .key = "ColorGradeSaturation",
        .binding = &shader_injection.grade_saturation,
        .default_value = 50.f,
        .label = "Saturation",
        .section = COLOR_GRADING_SECTION,
        .max = 100.f,
        .parse = [](float value) { return value * 0.02f; },
    },
    new renodx::utils::settings::Setting{
        .key = "ColorGradeHighlightSaturation",
        .binding = &shader_injection.grade_highlight_saturation,
        .default_value = 50.f,
        .label = "Highlight Saturation",
        .section = COLOR_GRADING_SECTION,
        .tooltip = "Adds or removes highlight color.",
        .max = 100.f,
        .parse = [](float value) { return value * 0.02f; },
    },
    new renodx::utils::settings::Setting{
        .key = "ColorGradeFlare",
        .binding = &shader_injection.grade_flare,
        .default_value = 0.f,
        .label = "Flare",
        .section = COLOR_GRADING_SECTION,
        .tooltip = "Flare/Glare Compensation",
        .max = 100.f,
        .parse = [](float value) { return value * 0.02f; },
    },
    SectionHeader(UPSCALING_AO_SECTION, "NVIDIA DLSS and CORTAO ambient occlusion."),
    SetupNote(UPSCALING_AO_SECTION, "Upscaler",
              "Setup: 1) In OpenJade's graphics settings, turn on FSR and choose the quality level there (Native AA = DLAA). "
              "2) Put nvngx_dlss.dll in the game folder, next to openjade.exe. 3) Set Upscaler to DLSS below. "
              "Needs an NVIDIA RTX GPU; without one, or without the DLL, the game keeps using FSR."),
    new renodx::utils::settings::Setting{
        .key = "UpscalerMode",
        .binding = &upscaler_mode,
        .value_type = renodx::utils::settings::SettingValueType::INTEGER,
        .default_value = 1.f,
        .can_reset = true,
        .label = "Upscaler",
        .section = UPSCALING_AO_SECTION,
        .labels = {"OpenJade FSR", "DLSS"},
    },
    SetupNote(UPSCALING_AO_SECTION, "Ambient Occlusion",
              "Setup: set Ambient Occlusion to GTAO in OpenJade's graphics settings, then choose CORTAO below. "
              "CORTAO (Circular Occluder Ray-Traced AO) by Daniel Isheden, MIT license."),
    new renodx::utils::settings::Setting{
        .key = "AmbientOcclusionMode",
        .binding = &ambient_occlusion_mode,
        .value_type = renodx::utils::settings::SettingValueType::INTEGER,
        .default_value = 1.f,
        .can_reset = true,
        .label = "Ambient Occlusion",
        .section = UPSCALING_AO_SECTION,
        .labels = {"OpenJade GTAO", "CORTAO"},
    },
    SectionHeader(EFFECTS_SECTION, "Bloom, diffusion, grain and gamut."),
    new renodx::utils::settings::Setting{
        .key = "BloomDiffusionBlend",
        .binding = &shader_injection.bloom_linear,
        .value_type = renodx::utils::settings::SettingValueType::INTEGER,
        .default_value = 1.f,
        .label = "Bloom & Diffusion Blend",
        .section = EFFECTS_SECTION,
        .tooltip = "Vanilla blends bloom and diffusion in the game's gamma-encoded space. Linear blends them in linear light.",
        .labels = {"Vanilla", "Linear"},
    },
    new renodx::utils::settings::Setting{
        .key = "Diffusion",
        .binding = &shader_injection.diffusion,
        .default_value = 25.f,
        .label = "Diffusion",
        .section = EFFECTS_SECTION,
        .tooltip = "Strength of the game's soft-glow diffusion. 100 = vanilla; lower keeps small highlights sharper.",
        .max = 100.f,
        .parse = [](float value) { return value * 0.01f; },
    },
    new renodx::utils::settings::Setting{
        .key = "FxGrainStrength",
        .binding = &shader_injection.film_grain,
        .default_value = 0.f,
        .label = "Film Grain",
        .section = EFFECTS_SECTION,
        .tooltip = "RenoDX film grain on the scene (HUD and movies stay clean).",
        .max = 100.f,
        .parse = [](float value) { return value * 0.01f; },
    },
    new renodx::utils::settings::Setting{
        .key = "GamutExpansion",
        .binding = &shader_injection.gamut_expansion,
        .default_value = 0.f,
        .label = "Gamut Expansion",
        .section = EFFECTS_SECTION,
        .tooltip = "Generates wider-than-BT.709 colors from saturated ones. The game is authored in BT.709, so this is a stylistic expansion; 0 = accurate.",
        .max = 100.f,
        .parse = [](float value) { return value * 0.01f; },
    },
    SectionHeader(FMV_SECTION, "Pre-rendered cutscenes."),
    new renodx::utils::settings::Setting{
        .key = "FMVUpscaling",
        .binding = &shader_injection.fmv_upscaling,
        .value_type = renodx::utils::settings::SettingValueType::INTEGER,
        .default_value = 1.f,
        .label = "FMV Upscaling",
        .section = FMV_SECTION,
        .tooltip = "Filter used to scale the low resolution pre-rendered movies. Bicubic is a sharper Catmull-Rom filter.",
        .labels = {"Bilinear", "Bicubic"},
    },
    new renodx::utils::settings::Setting{
        .key = "FMVAutoHDR",
        .binding = &shader_injection.fmv_autohdr,
        .value_type = renodx::utils::settings::SettingValueType::INTEGER,
        .default_value = 1.f,
        .label = "FMV AutoHDR",
        .section = FMV_SECTION,
        .tooltip = "Expands the SDR movies to HDR (BT.2446a inverse tone mapping) using Peak Brightness and Game Brightness.",
        .labels = {"Off", "On"},
    },
    new renodx::utils::settings::Setting{
        .key = "FMVDeband",
        .binding = &shader_injection.fmv_deband,
        .value_type = renodx::utils::settings::SettingValueType::INTEGER,
        .default_value = 1.f,
        .label = "FMV Deband",
        .section = FMV_SECTION,
        .tooltip = "Smooths 8-bit banding in the movies (gradient deband plus dither) before upscaling and expansion.",
        .labels = {"Off", "On"},
    },
    SectionHeader(ABOUT_SECTION, "Credits and community."),
    new settings_ui::Setting{
        .value_type = settings_ui::SettingValueType::TEXT,
        .label = "Unofficial community HDR mod built with RenoDX by Carlos Lopez (clshortfuse) and contributors. Runs on the OpenJade engine reimplementation. Not affiliated with Ubisoft.",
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

constexpr uint32_t POST_SHADER_HASH = 0x9C2679E4;
constexpr uint32_t WORLD_SHADER_HASH = 0xDB4F6008;
constexpr uint32_t WORLD_VERTEX_SHADER_HASH = 0xB9A284FF;
constexpr uint32_t LIGHTING_VERTEX_SHADER_HASH = 0xAED49C1D;
constexpr uint32_t LIGHTING_SHADER_HASH = 0xB1DDAF1C;
constexpr uint32_t UI_SHADER_HASH = 0xC9A88EE9;
constexpr uint32_t FMV_SHADER_HASH = 0x7E8DE71E;
constexpr uint32_t AMBIENT_OCCLUSION_SHADER_HASH = 0x7392B56B;

// Logs each injected pipeline layout once so the first launch shows the push offset the GLSL must match.
void LogInjectionLayout(reshade::api::command_list* cmd_list, reshade::api::pipeline_stage stage, const char* name) {
  static std::unordered_set<uint64_t> logged_layouts;
  renodx::utils::shader::GetPipelineShaderDetails(
      renodx::utils::state::GetBoundShaderPipeline(cmd_list, stage),
      [name](const auto& details) {
        if (!logged_layouts.insert(details.injection_layout.handle).second) return;
        reshade::log::message(
            reshade::log::level::info,
            std::format(
                "poptrilogy: {} injection layout {:#x}, push range index {}, push offset {} dwords ({} bytes), size {} dwords",
                name, details.injection_layout.handle, details.injection_index, details.injection_constant_buffer_offset,
                details.injection_constant_buffer_offset * 4, sizeof(ShaderInjectData) / sizeof(float))
                .c_str());
      });
}

// Logs the live struct and pipeline injection state once per name, then pushes the whole struct explicitly.
// Stages are the push range's declared visibility; RenoDX's own push (Vulkan) uses shader_stage::all.
void PushInjectionExplicit(reshade::api::command_list* cmd_list, reshade::api::pipeline_stage stage, const char* name) {
  static std::unordered_set<std::string> logged_names;
  renodx::utils::shader::GetPipelineShaderDetails(
      renodx::utils::state::GetBoundShaderPipeline(cmd_list, stage),
      [cmd_list, name](const auto& details) {
        if (details.injection_layout.handle == 0u || details.injection_index == -1) return;
        if (logged_names.insert(name).second) {
          reshade::log::message(
              reshade::log::level::info,
              std::format(
                  "poptrilogy: {} live struct peak={} diffuse={} graphics={} gamma={} bloom_linear={} scene_hdr={} hud={}; layout {:#x} index {} offset {} visibility {:#x}; renodx push stages {:#x} (all)",
                  name, shader_injection.peak_white_nits, shader_injection.diffuse_white_nits, shader_injection.graphics_white_nits,
                  shader_injection.gamma_correction, shader_injection.bloom_linear, shader_injection.scene_hdr, shader_injection.hud,
                  details.injection_layout.handle, details.injection_index, details.injection_constant_buffer_offset,
                  static_cast<uint32_t>(details.injection_visibility), static_cast<uint32_t>(reshade::api::shader_stage::all))
                  .c_str());
          reshade::log::message(
              reshade::log::level::info,
              std::format("poptrilogy: {} explicit push ran: layout {:#x} index {} offset {} count {} stages {:#x}",
                          name, details.injection_layout.handle, details.injection_index, details.injection_constant_buffer_offset,
                          sizeof(ShaderInjectData) / sizeof(float), static_cast<uint32_t>(details.injection_visibility))
                  .c_str());
        }
        cmd_list->push_constants(
            details.injection_visibility,
            details.injection_layout,
            static_cast<uint32_t>(details.injection_index),
            details.injection_constant_buffer_offset,
            sizeof(ShaderInjectData) / sizeof(float),
            &shader_injection);
      });
}

// Per-command-list HUD state: world draws recorded after the post chain on the same command list are the HUD.
struct HudState {
  std::shared_mutex mutex;
  std::unordered_map<reshade::api::command_list*, bool> after_post_by_command_list;
};
HudState hud_state;

// Sets the injected HUD flag from this command list's state; must run before the push.
void ApplyHudFlag(reshade::api::command_list* cmd_list) {
  bool after_post = false;
  {
    std::shared_lock lock(hud_state.mutex);
    const auto it = hud_state.after_post_by_command_list.find(cmd_list);
    after_post = (it != hud_state.after_post_by_command_list.end()) && it->second;
  }
  shader_injection.hud = after_post ? 1.f : 0.f;
}

void OnResetCommandList(reshade::api::command_list* cmd_list) {
  std::unique_lock lock(hud_state.mutex);
  hud_state.after_post_by_command_list.erase(cmd_list);
}

void OnDestroyCommandList(reshade::api::command_list* cmd_list) {
  std::unique_lock lock(hud_state.mutex);
  hud_state.after_post_by_command_list.erase(cmd_list);
}

// World draws after the first post draw of a frame are the HUD.
bool OnPostDraw(reshade::api::command_list* cmd_list) {
  static bool logged_first_post = false;
  if (!logged_first_post) {
    logged_first_post = true;
    reshade::log::message(reshade::log::level::info, "poptrilogy: first post draw (0x9C2679E4) seen, HUD flag armed for the rest of the frame");
  }
  {
    std::unique_lock lock(hud_state.mutex);
    hud_state.after_post_by_command_list[cmd_list] = true;
  }
  shader_injection.hud = 1.f;
  LogInjectionLayout(cmd_list, reshade::api::pipeline_stage::pixel_shader, "post PS 0x9C2679E4");
  PushInjectionExplicit(cmd_list, reshade::api::pipeline_stage::pixel_shader, "post PS 0x9C2679E4");
  return true;
}

bool OnWorldDraw(reshade::api::command_list* cmd_list) {
  static bool logged_first_hud = false;

  ApplyHudFlag(cmd_list);

  if (shader_injection.hud != 0.f && !logged_first_hud) {
    logged_first_hud = true;
    reshade::log::message(reshade::log::level::info, "poptrilogy: first HUD-flagged world draw (0xDB4F6008)");
  }

  LogInjectionLayout(cmd_list, reshade::api::pipeline_stage::pixel_shader, "world PS 0xDB4F6008");
  PushInjectionExplicit(cmd_list, reshade::api::pipeline_stage::pixel_shader, "world PS 0xDB4F6008");
  return true;
}

bool fired_peak_detection = false;

void OnPresent(reshade::api::command_queue* queue,
               reshade::api::swapchain* swapchain,
               const reshade::api::rect* source_rect,
               const reshade::api::rect* dest_rect,
               uint32_t dirty_rect_count,
               const reshade::api::rect* dirty_rects) {
  shader_injection.hud = 0.f;
  if (fired_peak_detection) return;

  // Retried every present: the first swapchain can be created before DXGI reports the HDR output.
  std::optional<float> peak = renodx::utils::swapchain::GetPeakNits(swapchain);
  if (!peak.has_value()) {
    // GetPeakNits is DXGI-only; Vulkan swapchains need the output under their window looked up directly.
    const auto find_output_peak = [](HWND hwnd) -> std::optional<float> {
      HMONITOR monitor = MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);
      Microsoft::WRL::ComPtr<IDXGIFactory1> factory;
      if (monitor == nullptr || FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory)))) return std::nullopt;

      Microsoft::WRL::ComPtr<IDXGIAdapter> adapter;
      for (UINT a = 0; factory->EnumAdapters(a, &adapter) != DXGI_ERROR_NOT_FOUND; ++a) {
        Microsoft::WRL::ComPtr<IDXGIOutput> output;
        for (UINT o = 0; adapter->EnumOutputs(o, &output) != DXGI_ERROR_NOT_FOUND; ++o) {
          DXGI_OUTPUT_DESC desc = {};
          Microsoft::WRL::ComPtr<IDXGIOutput6> output6;
          if (SUCCEEDED(output->GetDesc(&desc)) && desc.Monitor == monitor && SUCCEEDED(output.As(&output6))) {
            DXGI_OUTPUT_DESC1 desc1 = {};
            if (SUCCEEDED(output6->GetDesc1(&desc1))
                && (desc1.ColorSpace == DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020
                    || desc1.ColorSpace == DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709)
                && desc1.MaxLuminance > 0.f) {
              return desc1.MaxLuminance;
            }
          }
        }
      }
      return std::nullopt;
    };
    peak = find_output_peak(static_cast<HWND>(swapchain->get_hwnd()));
  }
  if (!peak.has_value()) {
    static bool logged_unavailable = false;
    if (!logged_unavailable) {
      logged_unavailable = true;
      reshade::log::message(reshade::log::level::info, "poptrilogy: display peak unavailable yet, retrying");
    }
    return;
  }

  fired_peak_detection = true;
  reshade::log::message(reshade::log::level::info, std::format("poptrilogy: display peak {} nits", peak.value()).c_str());
  auto* setting = renodx::utils::settings::FindSetting("ToneMapPeakNits");
  if (setting == nullptr) return;
  const bool at_old_default = setting->GetValue() == setting->default_value;
  setting->default_value = peak.value();
  if (at_old_default) {
    renodx::utils::settings::UpdateSetting("ToneMapPeakNits", peak.value());
  }
}

}  // namespace

extern "C" __declspec(dllexport) constexpr const char* NAME = "RenoDX - Prince of Persia (OpenJade)";
extern "C" __declspec(dllexport) constexpr const char* DESCRIPTION = "RenoDX for Prince of Persia: The Sands of Time trilogy on OpenJade";

BOOL APIENTRY DllMain(HMODULE h_module, DWORD fdw_reason, LPVOID lpv_reserved) {
  switch (fdw_reason) {
    case DLL_PROCESS_ATTACH: {
      if (!reshade::register_addon(h_module)) return FALSE;
      renodx::utils::random::binds.push_back(&shader_injection.random_1);

      poptrilogy::spec_constants::Register();
      poptrilogy::ngx::Install();
      poptrilogy::ffx_dlss::Install(&upscaler_mode);

      // Scene HDR is always on in HDR output; the shaders still read the field.
      shader_injection.scene_hdr = 1.f;

      renodx::mods::swapchain::use_resource_cloning = true;
      renodx::mods::swapchain::SetUseHDR10(true);
      renodx::mods::swapchain::swap_chain_proxy_vertex_shader = __swap_chain_proxy_vertex_shader;
      renodx::mods::swapchain::swap_chain_proxy_pixel_shader = __swap_chain_proxy_pixel_shader;
      renodx::mods::swapchain::swapchain_proxy_compatibility_mode = false;

      // Always set to true for Vulkan
      renodx::mods::shader::allow_multiple_push_constants = true;
      // Injection must be visible to the stages that read it (world VS + every PS). The default (pixel | compute) made
      // RenoDX add a compute-only push range next to the game's vertex|pixel range, so graphics shaders read zeros.
      renodx::mods::shader::minimum_constant_buffer_stages = reshade::api::shader_stage::vertex | reshade::api::shader_stage::pixel;

      for (const auto old_format : {reshade::api::format::b8g8r8a8_unorm, reshade::api::format::b8g8r8a8_typeless}) {
        renodx::mods::swapchain::resource_upgrade_infos.push_back({
            .old_format = old_format,
            .new_format = reshade::api::format::r16g16b16a16_float,
            .use_resource_view_cloning = true,
            .dimensions = {
                .width = renodx::utils::resource::ResourceUpgradeInfo::ANY,
                .height = renodx::utils::resource::ResourceUpgradeInfo::ANY,
                .depth = renodx::utils::resource::ResourceUpgradeInfo::ANY,
            },
            .usage_include = reshade::api::resource_usage::render_target,
        });
      }

      // FSR (FidelityFX runtime) upscaled output: a storage (UAV) image, so the render_target rule above misses it. Upgrade in place
      // (no view cloning) so the compute write and the composite read both use the same RGBA16F resource.
      for (const auto old_format : {reshade::api::format::r8g8b8a8_unorm, reshade::api::format::r8g8b8a8_typeless,
                                    reshade::api::format::b8g8r8a8_unorm, reshade::api::format::b8g8r8a8_typeless}) {
        renodx::mods::swapchain::resource_upgrade_infos.push_back({
            .old_format = old_format,
            .new_format = reshade::api::format::r16g16b16a16_float,
            .dimensions = {
                .width = renodx::utils::resource::ResourceUpgradeInfo::ANY,
                .height = renodx::utils::resource::ResourceUpgradeInfo::ANY,
                .depth = renodx::utils::resource::ResourceUpgradeInfo::ANY,
            },
            .usage_include = reshade::api::resource_usage::unordered_access,
            .usage_exclude = reshade::api::resource_usage::render_target,
        });
      }

      custom_shaders.at(POST_SHADER_HASH).on_draw = &OnPostDraw;
      custom_shaders.at(WORLD_SHADER_HASH).on_draw = &OnWorldDraw;
      custom_shaders.at(WORLD_VERTEX_SHADER_HASH).on_draw = [](reshade::api::command_list* cmd_list) {
        ApplyHudFlag(cmd_list);
        LogInjectionLayout(cmd_list, reshade::api::pipeline_stage::vertex_shader, "world VS 0xB9A284FF");
        PushInjectionExplicit(cmd_list, reshade::api::pipeline_stage::vertex_shader, "world VS 0xB9A284FF");
        return true;
      };
      custom_shaders.at(LIGHTING_VERTEX_SHADER_HASH).on_draw = [](reshade::api::command_list* cmd_list) {
        ApplyHudFlag(cmd_list);
        LogInjectionLayout(cmd_list, reshade::api::pipeline_stage::vertex_shader, "lighting VS 0xAED49C1D");
        PushInjectionExplicit(cmd_list, reshade::api::pipeline_stage::vertex_shader, "lighting VS 0xAED49C1D");
        return true;
      };
      custom_shaders.at(LIGHTING_SHADER_HASH).on_draw = [](reshade::api::command_list* cmd_list) {
        ApplyHudFlag(cmd_list);
        LogInjectionLayout(cmd_list, reshade::api::pipeline_stage::pixel_shader, "lighting PS 0xB1DDAF1C");
        PushInjectionExplicit(cmd_list, reshade::api::pipeline_stage::pixel_shader, "lighting PS 0xB1DDAF1C");
        return true;
      };
      custom_shaders.at(UI_SHADER_HASH).on_draw = [](reshade::api::command_list* cmd_list) {
        ApplyHudFlag(cmd_list);
        LogInjectionLayout(cmd_list, reshade::api::pipeline_stage::pixel_shader, "UI PS 0xC9A88EE9");
        PushInjectionExplicit(cmd_list, reshade::api::pipeline_stage::pixel_shader, "UI PS 0xC9A88EE9");
        return true;
      };

      // The FMV movie pipeline is expected to share the UI layout (no game push range, injection at 0 dwords); the log shows the real offset.
      custom_shaders.at(FMV_SHADER_HASH).on_draw = [](reshade::api::command_list* cmd_list) {
        LogInjectionLayout(cmd_list, reshade::api::pipeline_stage::pixel_shader, "FMV PS 0x7E8DE71E");
        PushInjectionExplicit(cmd_list, reshade::api::pipeline_stage::pixel_shader, "FMV PS 0x7E8DE71E");
        return true;
      };

      custom_shaders.at(AMBIENT_OCCLUSION_SHADER_HASH).on_replace = [](reshade::api::command_list*) { return ambient_occlusion_mode >= 1.f; };

      reshade::register_event<reshade::addon_event::present>(OnPresent);
      reshade::register_event<reshade::addon_event::reset_command_list>(OnResetCommandList);
      reshade::register_event<reshade::addon_event::destroy_command_list>(OnDestroyCommandList);
      reshade::log::message(reshade::log::level::info,
                            "poptrilogy-hud: per-command-list HUD flag cleared on reset_command_list and destroy_command_list");
      break;
    }
    case DLL_PROCESS_DETACH:
      reshade::unregister_event<reshade::addon_event::present>(OnPresent);
      reshade::unregister_event<reshade::addon_event::reset_command_list>(OnResetCommandList);
      reshade::unregister_event<reshade::addon_event::destroy_command_list>(OnDestroyCommandList);
      poptrilogy::spec_constants::Unregister();
      poptrilogy::ngx::Shutdown();
      reshade::unregister_addon(h_module);
      break;
  }

  renodx::utils::random::Use(fdw_reason);
  renodx::utils::settings::Use(fdw_reason, &settings);
  renodx::mods::swapchain::Use(fdw_reason, &shader_injection);
  renodx::mods::shader::Use(fdw_reason, custom_shaders, &shader_injection);

  return TRUE;
}
