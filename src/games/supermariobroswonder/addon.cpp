/*
 * Copyright (C) 2026 Carlos Lopez
 * SPDX-License-Identifier: MIT
 */

// RenoDX for Super Mario Bros. Wonder (Switch 2) running on the Lichii emulator.

#define ImTextureID ImU64

#include <dxgi1_6.h>
#include <wrl/client.h>

#include <embed/shaders.h>

#include <deps/imgui/imgui.h>
#include <include/reshade.hpp>

#include <atomic>
#include <cstdint>
#include <iomanip>
#include <shared_mutex>
#include <span>
#include <sstream>
#include <string>

#include "../../mods/shader.hpp"
#include "../../utils/data.hpp"
#include "../../utils/platform.hpp"
#include "../../utils/resource.hpp"
#include "../../utils/settings.hpp"
#include "../../utils/state.hpp"
#include "../../utils/swapchain.hpp"
#include "./shared.h"
#include "./ui.hpp"

#pragma comment(lib, "dxgi.lib")

namespace {


ShaderInjectData shader_injection = {};

renodx::utils::data::ParallelFlatHashMap<uint32_t, bool, std::shared_mutex> logged_replaced_shaders;
renodx::utils::data::ParallelFlatHashMap<uint32_t, bool, std::shared_mutex> logged_skipped_shaders;

// The scene buffer is the only large RGBA16 target; the UI intermediates are small RGBA8 and the window is never a UI target.
bool IsSceneRenderTarget(reshade::api::command_list* cmd_list) {
  const auto& render_targets = renodx::utils::swapchain::GetRenderTargets(cmd_list);
  if (render_targets.empty() || render_targets[0].handle == 0u) return false;
  const auto resource = renodx::utils::resource::GetResourceFromView(cmd_list->get_device(), render_targets[0]);
  const auto desc = cmd_list->get_device()->get_resource_desc(resource);
  return desc.type == reshade::api::resource_type::texture_2d
         && (desc.texture.format == reshade::api::format::r16g16b16a16_typeless || desc.texture.format == reshade::api::format::r16g16b16a16_float)
         && desc.texture.width >= 1280u && desc.texture.height >= 720u;
}

bool ReplaceOnSceneDraw(reshade::api::command_list* cmd_list) {
  const bool is_scene = IsSceneRenderTarget(cmd_list);
  const auto pixel_shader = renodx::utils::state::GetCurrentShaderHash(cmd_list, reshade::api::pipeline_stage::pixel_shader);
  auto* logged = is_scene ? &logged_replaced_shaders : &logged_skipped_shaders;
  if (logged->try_emplace(pixel_shader, true).second) {
    std::ostringstream message;
    message << "Super Mario Bros. Wonder: UI shader 0x" << std::hex << std::uppercase << std::setw(8) << std::setfill('0') << pixel_shader
            << (is_scene ? " replaced on scene draw" : " skipped on non-scene draw");
    reshade::log::message(reshade::log::level::info, message.str().c_str());
  }
  return is_scene;
}

renodx::mods::shader::CustomShaders custom_shaders = {
    CustomShaderEntry(0x17711B15),                            // Scene tonemap
    CustomShaderEntryCallback(0x5BE0A6A2, &ReplaceOnSceneDraw),  // UI (ui_nits)
    CustomShaderEntryCallback(0x89A746E7, &ReplaceOnSceneDraw),  // UI (ui_nits)
    CustomShaderEntryCallback(0x12AC42D4, &ReplaceOnSceneDraw),  // UI (ui_nits)
    CustomShaderEntryCallback(0x6AFBBE3E, &ReplaceOnSceneDraw),  // UI (ui_nits)
    CustomShaderEntryCallback(0x5337E0C1, &ReplaceOnSceneDraw),  // UI (ui_nits)
    CustomShaderEntryCallback(0xE7DB07E4, &ReplaceOnSceneDraw),  // UI (ui_nits)
    CustomShaderEntryCallback(0x50F75EB6, &ReplaceOnSceneDraw),  // UI (ui_nits)
    CustomShaderEntryCallback(0x815B3AA2, &ReplaceOnSceneDraw),  // UI (ui_nits)
};

bool IsPsychoVEnabled() {
  return shader_injection.tone_map_type == RENODX_TONE_MAP_TYPE_PSYCHOV35;
}

// Set when the effect runtime reports the Vulkan HDR10 swapchain.
bool hdr10_active = false;

// Named so the detected display peak can replace its default.
renodx::utils::settings::Setting* peak_brightness_setting = nullptr;

namespace ui = supermariobroswonder_ui;
namespace settings_ui = renodx::utils::settings;

// Section titles, in panel order.
constexpr const char* STATUS_SECTION = "Status";
constexpr const char* TONE_MAPPING_SECTION = "Tone Mapping";
constexpr const char* COLOR_SECTION = "Color";
constexpr const char* COLOR_GRADING_SECTION = "Color Grading";
constexpr const char* ABOUT_SECTION = "About";

settings_ui::Settings settings = {
    // Status
    new settings_ui::Setting{
        .value_type = settings_ui::SettingValueType::TEXT,
        .label = "RenoDX for Super Mario Bros. Wonder Made By Ostad Gaming",
        .section = STATUS_SECTION,
        .tint = ui::TINT_RED,
        .is_sticky = true,
    },
    new settings_ui::Setting{
        .value_type = settings_ui::SettingValueType::CUSTOM,
        .label = "Ko-fi",
        .section = STATUS_SECTION,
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
        .is_sticky = true,
    },
    new settings_ui::Setting{
        .value_type = settings_ui::SettingValueType::CUSTOM,
        .label = "Status",
        .section = STATUS_SECTION,
        .tint = ui::TINT_YELLOW,
        .on_draw = []() {
          struct Item {
            const char* text;
            bool active;
          };
          const bool tone_map_active = IsPsychoVEnabled();
          const Item items[] = {
              {hdr10_active ? "HDR10" : "SDR", hdr10_active},
              {tone_map_active ? "PsychoV35" : "Vanilla", tone_map_active},
          };
          const float font_size = ImGui::GetFontSize();
          const float dot_radius = font_size * 0.2f;
          const float dot_gap = font_size * 0.4f;
          const float item_gap = font_size * 0.9f;
          const float line_height = ImGui::GetTextLineHeight();
          bool first = true;
          for (const auto& [text, active] : items) {
            if (!first) {
              ImGui::SameLine(0.f, item_gap);
            }
            first = false;
            const ImVec2 origin = ImGui::GetCursorScreenPos();
            ImGui::GetWindowDrawList()->AddCircleFilled(
                {origin.x + dot_radius, origin.y + (line_height * 0.5f)}, dot_radius,
                active ? ui::MARIO_RED : ui::WithAlpha(ui::WONDER_YELLOW, 0.6f), 12);
            ImGui::Dummy({(dot_radius * 2.f) + dot_gap, line_height});
            ImGui::SameLine(0.f, 0.f);
            ImGui::PushStyleColor(ImGuiCol_Text, active ? ui::LOGO_WHITE : ui::WithAlpha(ui::LOGO_WHITE, 0.5f));
            ImGui::TextUnformatted(text);
            ImGui::PopStyleColor();
          }
          return false;
        },
        .is_sticky = true,
    },
    new settings_ui::Setting{
        .value_type = settings_ui::SettingValueType::BUTTON,
        .label = "Reset All",
        .section = STATUS_SECTION,
        .tooltip = "Restores every setting in this panel to its default value.",
        .tint = ui::TINT_RED,
        .on_change = []() { settings_ui::ResetSettings(); },
    },

    // Tone Mapping
    new settings_ui::Setting{
        .key = "ToneMapType",
        .binding = &shader_injection.tone_map_type,
        .value_type = settings_ui::SettingValueType::INTEGER,
        .default_value = RENODX_TONE_MAP_TYPE_PSYCHOV35,
        .label = "Tone Mapper",
        .section = TONE_MAPPING_SECTION,
        .tooltip = "Vanilla keeps the game's own look. PsychoV35 replaces it with a perceptual HDR tone mapper. Default: PsychoV35.",
        .labels = {"Vanilla", "PsychoV35"},
        .style = settings_ui::SettingStyle::SEGMENTED,
        .tint = ui::TINT_YELLOW,
    },
    peak_brightness_setting = new settings_ui::Setting{
        .key = "PeakNits",
        .binding = &shader_injection.peak_nits,
        .default_value = 1000.f,
        .can_reset = true,
        .label = "Peak Brightness",
        .section = TONE_MAPPING_SECTION,
        .tooltip = "Peak brightness of the display in nits. Default: your display's reported peak.",
        .tint = ui::TINT_YELLOW,
        .min = 48.f,
        .max = 4000.f,
        .format = "%.0f nits",
        .is_visible = &IsPsychoVEnabled,
    },
    new settings_ui::Setting{
        .key = "GameNits",
        .binding = &shader_injection.game_nits,
        .default_value = 203.f,
        .label = "Game Brightness",
        .section = TONE_MAPPING_SECTION,
        .tooltip = "Brightness of the scene in nits. Default: 203.",
        .tint = ui::TINT_YELLOW,
        .min = 48.f,
        .max = 500.f,
        .format = "%.0f nits",
    },
    new settings_ui::Setting{
        .key = "UINits",
        .binding = &shader_injection.ui_nits,
        .default_value = 203.f,
        .label = "UI Brightness",
        .section = TONE_MAPPING_SECTION,
        .tooltip = "Brightness of the user interface in nits. Default: 203.",
        .tint = ui::TINT_YELLOW,
        .min = 48.f,
        .max = 500.f,
        .format = "%.0f nits",
    },
    new settings_ui::Setting{
        .key = "GammaCorrection",
        .binding = &shader_injection.gamma_correction,
        .value_type = settings_ui::SettingValueType::INTEGER,
        .default_value = 1.f,
        .label = "Gamma Correction",
        .section = TONE_MAPPING_SECTION,
        .tooltip = "Emulates the gamma of the SDR display the game was graded for. Off decodes with the piecewise sRGB curve, which lifts shadows. Default: 2.2.",
        .labels = {"Off", "2.2", "2.4"},
        .tint = ui::TINT_YELLOW,
    },

    // Color
    new settings_ui::Setting{
        .key = "HueStrength",
        .binding = &shader_injection.hue_strength,
        .default_value = 100.f,
        .label = "Hue Strength",
        .section = COLOR_SECTION,
        .tooltip = "How much of the game's hue is kept. Default: 100.",
        .tint = ui::TINT_YELLOW,
        .min = 0.f,
        .max = 100.f,
        .is_visible = &IsPsychoVEnabled,
    },
    new settings_ui::Setting{
        .key = "ChromaStrength",
        .binding = &shader_injection.chroma_strength,
        .default_value = 100.f,
        .label = "Chroma Strength",
        .section = COLOR_SECTION,
        .tooltip = "How much of the game's saturation (relative to its lightness) is kept. Default: 100.",
        .tint = ui::TINT_YELLOW,
        .min = 0.f,
        .max = 100.f,
        .is_visible = &IsPsychoVEnabled,
    },
    new settings_ui::Setting{
        .key = "FxGameHueClip",
        .binding = &shader_injection.hue_clip,
        .default_value = 50.f,
        .label = "Hue Clip Emulation",
        .section = COLOR_SECTION,
        .tooltip = "Bends saturated bright colours toward yellow/white like the game's per-channel clip. Default: 50.",
        .tint = ui::TINT_YELLOW,
        .min = 0.f,
        .max = 100.f,
        .format = "%.0f",
        .parse = [](float value) { return value * 0.01f; },
        .is_visible = &IsPsychoVEnabled,
    },

    // Color Grading
    new settings_ui::Setting{
        .key = "ColorGradeExposure",
        .binding = &shader_injection.tone_map_exposure,
        .default_value = 1.f,
        .label = "Exposure",
        .section = COLOR_GRADING_SECTION,
        .tooltip = "Overall scene brightness multiplier. Default: 1.00x.",
        .tint = ui::TINT_YELLOW,
        .min = 0.f,
        .max = 2.f,
        .format = "%.2fx",
        .is_visible = &IsPsychoVEnabled,
    },
    new settings_ui::Setting{
        .key = "ColorGradeHighlights",
        .binding = &shader_injection.tone_map_highlights,
        .default_value = 50.f,
        .label = "Highlights",
        .section = COLOR_GRADING_SECTION,
        .tooltip = "Brightens or darkens bright areas. Default: 50.",
        .tint = ui::TINT_YELLOW,
        .max = 100.f,
        .parse = [](float value) { return value * 0.02f; },
        .is_visible = &IsPsychoVEnabled,
    },
    new settings_ui::Setting{
        .key = "ColorGradeShadows",
        .binding = &shader_injection.tone_map_shadows,
        .default_value = 50.f,
        .label = "Shadows",
        .section = COLOR_GRADING_SECTION,
        .tooltip = "Brightens or darkens dark areas. Default: 50.",
        .tint = ui::TINT_YELLOW,
        .max = 100.f,
        .parse = [](float value) { return value * 0.02f; },
        .is_visible = &IsPsychoVEnabled,
    },
    new settings_ui::Setting{
        .key = "ColorGradeContrast",
        .binding = &shader_injection.tone_map_contrast,
        .default_value = 50.f,
        .label = "Contrast",
        .section = COLOR_GRADING_SECTION,
        .tooltip = "Separation between dark and bright areas. Default: 50.",
        .tint = ui::TINT_YELLOW,
        .max = 100.f,
        .parse = [](float value) { return value * 0.02f; },
        .is_visible = &IsPsychoVEnabled,
    },
    new settings_ui::Setting{
        .key = "ColorGradeSaturation",
        .binding = &shader_injection.tone_map_saturation,
        .default_value = 50.f,
        .label = "Saturation",
        .section = COLOR_GRADING_SECTION,
        .tooltip = "Overall color intensity. Default: 50.",
        .tint = ui::TINT_YELLOW,
        .max = 100.f,
        .parse = [](float value) { return value * 0.02f; },
        .is_visible = &IsPsychoVEnabled,
    },

    // About
    new settings_ui::Setting{
        .value_type = settings_ui::SettingValueType::TEXT,
        .label = "Unofficial community HDR mod built with RenoDX. Not affiliated with Nintendo.",
        .section = ABOUT_SECTION,
        .tint = ui::TINT_YELLOW,
    },
    new settings_ui::Setting{
        .value_type = settings_ui::SettingValueType::TEXT,
        .label = "RenoDX by Carlos Lopez (clshortfuse) and contributors.",
        .section = ABOUT_SECTION,
        .tint = ui::TINT_YELLOW,
    },
    new settings_ui::Setting{
        .value_type = settings_ui::SettingValueType::BUTTON,
        .label = "RenoDX Discord",
        .section = ABOUT_SECTION,
        .tint = ui::TINT_YELLOW,
        .on_change = []() { renodx::utils::platform::LaunchURL("https://discord.gg/", "t9v7wx9NTD"); },
    },
};

bool addon_registered = false;
bool peak_detected = false;

// Windows-reported peak of the monitor under the swapchain window; the shared helper is DXGI-swapchain-only.
float DetectDisplayPeakNits(HWND hwnd) {
  constexpr float FALLBACK_PEAK_NITS = 1000.f;
  HMONITOR monitor = MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);
  Microsoft::WRL::ComPtr<IDXGIFactory1> factory;
  if (monitor == nullptr || FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory)))) return FALLBACK_PEAK_NITS;

  Microsoft::WRL::ComPtr<IDXGIAdapter> adapter;
  for (UINT adapter_index = 0; factory->EnumAdapters(adapter_index, &adapter) != DXGI_ERROR_NOT_FOUND; ++adapter_index) {
    Microsoft::WRL::ComPtr<IDXGIOutput> output;
    for (UINT output_index = 0; adapter->EnumOutputs(output_index, &output) != DXGI_ERROR_NOT_FOUND; ++output_index) {
      DXGI_OUTPUT_DESC desc = {};
      Microsoft::WRL::ComPtr<IDXGIOutput6> output6;
      if (SUCCEEDED(output->GetDesc(&desc)) && desc.Monitor == monitor && SUCCEEDED(output.As(&output6))) {
        DXGI_OUTPUT_DESC1 desc1 = {};
        if (SUCCEEDED(output6->GetDesc1(&desc1)) && desc1.MaxLuminance > 0.f) return desc1.MaxLuminance;
      }
    }
  }
  return FALLBACK_PEAK_NITS;
}

void OnInitSwapchain(reshade::api::swapchain* swapchain, bool) {
  if (peak_detected) return;
  const float peak = DetectDisplayPeakNits(static_cast<HWND>(swapchain->get_hwnd()));
  peak_brightness_setting->default_value = peak;
  peak_detected = true;
  reshade::log::message(reshade::log::level::info, ("Super Mario Bros. Wonder: detected display peak " + std::to_string(peak) + " nits").c_str());
}

// Tell ReShade effects the Vulkan HDR output is HDR10 (PQ) so BUFFER_COLOR_SPACE matches the swapchain.
void OnInitEffectRuntime(reshade::api::effect_runtime* runtime) {
  auto* device = runtime->get_device();
  if (device->get_api() != reshade::api::device_api::vulkan) return;

  const auto back_buffer_format = device->get_resource_desc(runtime->get_current_back_buffer()).texture.format;
  if (back_buffer_format != reshade::api::format::r10g10b10a2_unorm
      && back_buffer_format != reshade::api::format::r10g10b10a2_typeless) {
    return;
  }

  runtime->set_color_space(reshade::api::color_space::hdr10_st2084);
  hdr10_active = true;
  reshade::log::message(reshade::log::level::info, "Super Mario Bros. Wonder: effect runtime colour space set to HDR10");
}

}  // namespace

extern "C" __declspec(dllexport) constexpr const char* NAME = "RenoDX";
extern "C" __declspec(dllexport) constexpr const char* DESCRIPTION = "RenoDX for Super Mario Bros. Wonder (Switch 2) on Lichii";

BOOL APIENTRY DllMain(HMODULE h_module, DWORD reason, [[maybe_unused]] LPVOID reserved) {
  switch (reason) {
    case DLL_PROCESS_ATTACH: {
      if (!reshade::register_addon(h_module)) return FALSE;
      addon_registered = true;
      reshade::log::message(reshade::log::level::info, "Super Mario Bros. Wonder: addon registered");

      // Vulkan only. Injected constants at space 1 / slot 4; the native shaders only use set 0.
      for (auto& [hash, shader] : custom_shaders) {
        shader.views.push_back({
            .type = reshade::api::descriptor_type::constant_buffer,
            .slot = 4u,
            .space = 1u,
            .get_constants = []() -> std::span<const float> {
              return {reinterpret_cast<const float*>(&shader_injection), sizeof(shader_injection) / sizeof(float)};
            },
        });
      }
      renodx::utils::swapchain::Use(reason);
      renodx::utils::settings::Use(reason, &settings);
      renodx::mods::shader::Use(reason, custom_shaders);
          reshade::register_event<reshade::addon_event::init_swapchain>(OnInitSwapchain);
      reshade::register_event<reshade::addon_event::init_effect_runtime>(OnInitEffectRuntime);
      break;
    }
    case DLL_PROCESS_DETACH:
      if (addon_registered) {
        renodx::mods::shader::Use(reason, custom_shaders);
        renodx::utils::settings::Use(reason, &settings);
        renodx::utils::swapchain::Use(reason);
        reshade::unregister_event<reshade::addon_event::init_swapchain>(OnInitSwapchain);
        reshade::unregister_event<reshade::addon_event::init_effect_runtime>(OnInitEffectRuntime);
        reshade::unregister_addon(h_module);
      }
      break;
  }
  return TRUE;
}
