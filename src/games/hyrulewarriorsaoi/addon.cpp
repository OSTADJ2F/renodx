/*
 * Copyright (C) 2026 Carlos Lopez
 * SPDX-License-Identifier: MIT
 */

// Scaffold for RenoDX Hyrule Warriors: Age of Imprisonment (Switch 2) running on the Lichii emulator.

#define ImTextureID ImU64

#include <dxgi1_6.h>
#include <wrl/client.h>

#include <embed/shaders.h>

#include <deps/imgui/imgui.h>
#include <include/reshade.hpp>

#include <atomic>
#include <iomanip>
#include <mutex>
#include <shared_mutex>
#include <span>
#include <sstream>
#include <string>

#include "../../mods/shader.hpp"
#include "../../utils/data.hpp"
#include "../../utils/resource.hpp"
#include "../../utils/settings.hpp"
#include "../../utils/state.hpp"
#include "../../utils/swapchain.hpp"
#include "./shared.h"

#pragma comment(lib, "dxgi.lib")

namespace {

constexpr uint32_t TONEMAP_PIXEL_SHADER = 0xAEC40BDD;
constexpr uint32_t LICHII_HDR_CONVERT_PIXEL_SHADER = 0xA52F37F1;
constexpr uint32_t SCENE_UPSCALE_PIXEL_SHADER = 0x8F2BA17C;
constexpr uint32_t VIDEO_PIXEL_SHADER = 0x23065F62;

ShaderInjectData shader_injection = {};

// Resources Lichii's presentation pass samples at SRV slot 0: the FP16 scRGB window images (one per swapchain image).
renodx::utils::data::ParallelFlatHashMap<uint64_t, bool, std::shared_mutex> window_images;

renodx::utils::data::ParallelFlatHashMap<uint32_t, bool, std::shared_mutex> logged_unscaled_shaders;

std::atomic<uint64_t> last_game_render_target = 0u;
std::atomic<uint64_t> window_area = 0u;

bool IsWindowRenderTarget(reshade::api::command_list* cmd_list) {
  const auto& render_targets = renodx::utils::swapchain::GetRenderTargets(cmd_list);
  if (render_targets.empty() || render_targets[0].handle == 0u) return false;
  const auto resource = renodx::utils::resource::GetResourceFromView(cmd_list->get_device(), render_targets[0]);
  return window_images.contains(resource.handle);
}

renodx::mods::shader::CustomShaders custom_shaders = {
    CustomShaderEntry(0xAEC40BDD),                                       // Tonemap + 32^3 LUT -> R11G11B10F
    CustomShaderEntry(0x23065F62),                                       // Video YUV->RGB: sRGB decode (target is RGBA16F)
    CustomShaderEntry(0x54882766),                                       // FSR1 EASU: PQ-encode inputs, dering clamp (tools/patch_easu.py)
    CustomShaderEntry(0xB0A972B4),                                       // FSR1 RCAS: decode PQ from EASU on store
    CustomShaderEntryCallback(0x8F2BA17C, &IsWindowRenderTarget),        // 1080p image -> display image upscale (game_nits, peak limit)
    CustomShaderEntryCallback(0xB15DBF7D, &IsWindowRenderTarget),  // UI (ui_nits)
    CustomShaderEntryCallback(0x45C14121, &IsWindowRenderTarget),  // UI (ui_nits)
    CustomShaderEntryCallback(0xA68FD671, &IsWindowRenderTarget),  // UI (ui_nits)
    CustomShaderEntryCallback(0x921AF58D, &IsWindowRenderTarget),  // UI (ui_nits)
    CustomShaderEntryCallback(0x178FBC2C, &IsWindowRenderTarget),  // UI (ui_nits)
    CustomShaderEntryCallback(0xA5C1B59F, &IsWindowRenderTarget),  // UI (ui_nits)
    CustomShaderEntryCallback(0xD850E4E8, &IsWindowRenderTarget),  // UI (ui_nits)
    CustomShaderEntryCallback(0x3998D7A0, &IsWindowRenderTarget),  // UI (ui_nits)
    CustomShaderEntryCallback(0xCB3D8F13, &IsWindowRenderTarget),  // UI (ui_nits)
    CustomShaderEntryCallback(0x616E16BE, &IsWindowRenderTarget),  // UI (ui_nits)
    CustomShaderEntryCallback(0x11099EDF, &IsWindowRenderTarget),  // UI (ui_nits)
    CustomShaderEntryCallback(0x259AC5D1, &IsWindowRenderTarget),  // UI (ui_nits)
    CustomShaderEntryCallback(0xC69866CA, &IsWindowRenderTarget),  // UI (ui_nits)
    CustomShaderEntryCallback(0x4D6FC460, &IsWindowRenderTarget),  // UI (ui_nits)
    CustomShaderEntryCallback(0x5EF76625, &IsWindowRenderTarget),  // UI (ui_nits)
    CustomShaderEntryCallback(0x8E114915, &IsWindowRenderTarget),  // UI (ui_nits)
    CustomShaderEntryCallback(0x220A7E5C, &IsWindowRenderTarget),  // UI (ui_nits)
    CustomShaderEntryCallback(0xC0EC7965, &IsWindowRenderTarget),  // UI (ui_nits)
    CustomShaderEntryCallback(0x5AB3D464, &IsWindowRenderTarget),  // UI, map screen (ui_nits)
    CustomShaderEntryCallback(0x4198862F, &IsWindowRenderTarget),  // UI, map screen (ui_nits)
};

bool IsPsychoVEnabled() {
  return shader_injection.tone_map_type == RENODX_TONE_MAP_TYPE_PSYCHOV35;
}

renodx::utils::settings::Settings settings = {
    new renodx::utils::settings::Setting{
        .key = "ToneMapType",
        .binding = &shader_injection.tone_map_type,
        .value_type = renodx::utils::settings::SettingValueType::INTEGER,
        .default_value = RENODX_TONE_MAP_TYPE_PSYCHOV35,
        .label = "Tone Mapper",
        .section = "Output",
        .labels = {"Vanilla", "PsychoV35"},
    },
    new renodx::utils::settings::Setting{
        .key = "PeakNits",
        .binding = &shader_injection.peak_nits,
        .default_value = 1000.f,
        .can_reset = true,
        .label = "Peak Brightness",
        .section = "Output",
        .tooltip = "Peak brightness of the display in nits.",
        .min = 48.f,
        .max = 4000.f,
        .is_enabled = &IsPsychoVEnabled,
    },
    new renodx::utils::settings::Setting{
        .key = "GameNits",
        .binding = &shader_injection.game_nits,
        .default_value = 203.f,
        .label = "Game Brightness",
        .section = "Output",
        .tooltip = "Brightness of the scene in nits.",
        .min = 48.f,
        .max = 500.f,
    },
    new renodx::utils::settings::Setting{
        .key = "UINits",
        .binding = &shader_injection.ui_nits,
        .default_value = 203.f,
        .label = "UI Brightness",
        .section = "Output",
        .tooltip = "Brightness of the user interface in nits.",
        .min = 48.f,
        .max = 500.f,
    },
    new renodx::utils::settings::Setting{
        .key = "HueStrength",
        .binding = &shader_injection.hue_strength,
        .default_value = 100.f,
        .label = "Hue Strength",
        .section = "Colour",
        .tooltip = "How much of the game's hue is kept.",
        .min = 0.f,
        .max = 100.f,
        .is_enabled = &IsPsychoVEnabled,
    },
    new renodx::utils::settings::Setting{
        .key = "ChromaStrength",
        .binding = &shader_injection.chroma_strength,
        .default_value = 100.f,
        .label = "Chroma Strength",
        .section = "Colour",
        .tooltip = "How much of the game's saturation (relative to its lightness) is kept.",
        .min = 0.f,
        .max = 100.f,
        .is_enabled = &IsPsychoVEnabled,
    },
    new renodx::utils::settings::Setting{
        .key = "FxGameHueClip",
        .binding = &shader_injection.hue_clip,
        .default_value = 50.f,
        .label = "Hue Clip Emulation",
        .section = "Colour",
        .tooltip = "Bends saturated bright colours toward yellow/white like the game's per-channel clip.",
        .min = 0.f,
        .max = 100.f,
        .format = "%.0f",
        .is_enabled = &IsPsychoVEnabled,
        .parse = [](float value) { return value * 0.01f; },
    },
    new renodx::utils::settings::Setting{
        .key = "FxHDRVideos",
        .binding = &shader_injection.hdr_videos,
        .value_type = renodx::utils::settings::SettingValueType::INTEGER,
        .default_value = 1.f,
        .label = "HDR Videos",
        .section = "Video",
        .tooltip = "Expands the game's videos (title screen, cutscenes) to HDR.",
        .labels = {"Off", "On"},
    },
    new renodx::utils::settings::Setting{
        .value_type = renodx::utils::settings::SettingValueType::BUTTON,
        .label = "Reset All",
        .section = "Options",
        .on_change = []() { renodx::utils::settings::ResetSettings(); },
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
  settings[1]->default_value = peak;
  peak_detected = true;
  reshade::log::message(reshade::log::level::info, ("Hyrule Warriors: detected display peak " + std::to_string(peak) + " nits").c_str());
}

bool OnDraw(reshade::api::command_list* cmd_list, uint32_t, uint32_t, uint32_t, uint32_t) {
  const auto pixel_shader = renodx::utils::state::GetCurrentShaderHash(cmd_list, reshade::api::pipeline_stage::pixel_shader);

  // Lichii's HDR convert pass directly follows the game's last draw onto the window, so that draw's RT0 is the window.
  if (pixel_shader == LICHII_HDR_CONVERT_PIXEL_SHADER) {
    static std::atomic_bool logged_convert_seen = false;
    if (!logged_convert_seen.exchange(true)) {
      reshade::log::message(reshade::log::level::info, "Hyrule Warriors: Lichii HDR convert seen");
    }

    // Lichii runs this pass twice a frame and its own targets are r16g16b16a16_float; the guest window is typeless.
    const reshade::api::resource resource = {last_game_render_target.exchange(0u)};
    if (resource.handle == 0u) return false;
    const auto desc = cmd_list->get_device()->get_resource_desc(resource);
    if (desc.type != reshade::api::resource_type::texture_2d || desc.texture.format != reshade::api::format::r16g16b16a16_typeless) return false;
    // The window is the largest candidate; a smaller target slips in when the game thread is already on the next frame.
    const uint64_t area = uint64_t{desc.texture.width} * desc.texture.height;
    if (area < window_area.load()) return false;
    if (area > window_area.exchange(area)) window_images.clear();
    if (window_images.try_emplace(resource.handle, true).second) {
      reshade::log::message(
          reshade::log::level::info,
          ("Hyrule Warriors: window image " + std::to_string(desc.texture.width) + "x" + std::to_string(desc.texture.height)).c_str());
    }
    return false;
  }

  // Lichii presents on its own thread, so only the gated scene/UI shaders (the window's last writers) may set this.
  const auto& render_targets = renodx::utils::swapchain::GetRenderTargets(cmd_list);
  if (const auto shader = custom_shaders.find(pixel_shader);
      shader != custom_shaders.end() && shader->second.on_replace != nullptr && !render_targets.empty() && render_targets[0].handle != 0u) {
    const auto resource = renodx::utils::resource::GetResourceFromView(cmd_list->get_device(), render_targets[0]);
    if (cmd_list->get_device()->get_resource_desc(resource).texture.format == reshade::api::format::r16g16b16a16_typeless) {
      last_game_render_target = resource.handle;
    }
  }

  if (pixel_shader == SCENE_UPSCALE_PIXEL_SHADER || custom_shaders.contains(pixel_shader) || !IsWindowRenderTarget(cmd_list)) return false;
  if (logged_unscaled_shaders.try_emplace(pixel_shader, true).second) {
    std::ostringstream message;
    message << "Hyrule Warriors: unscaled window draw by PS 0x" << std::hex << std::uppercase << std::setw(8) << std::setfill('0') << pixel_shader;
    reshade::log::message(reshade::log::level::info, message.str().c_str());
  }
  return false;
}

// The scene upscale and the UI are indexed draws.
bool OnDrawIndexed(reshade::api::command_list* cmd_list, uint32_t, uint32_t, uint32_t, int32_t, uint32_t) {
  return OnDraw(cmd_list, 0u, 0u, 0u, 0u);
}

void OnDestroyResource(reshade::api::device*, reshade::api::resource resource) {
  if (window_images.erase(resource.handle) != 0u && window_images.empty()) window_area = 0u;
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
  reshade::log::message(reshade::log::level::info, "Hyrule Warriors: effect runtime colour space set to HDR10");
}

}  // namespace

extern "C" __declspec(dllexport) constexpr const char* NAME = "RenoDX";
extern "C" __declspec(dllexport) constexpr const char* DESCRIPTION = "RenoDX for Hyrule Warriors: Age of Imprisonment (Switch 2) on Lichii";

BOOL APIENTRY DllMain(HMODULE h_module, DWORD reason, [[maybe_unused]] LPVOID reserved) {
  switch (reason) {
    case DLL_PROCESS_ATTACH: {
      if (!reshade::register_addon(h_module)) return FALSE;
      addon_registered = true;

      // Vulkan only. Default scheduling queues compile-time replacements plus a runtime fallback,
      // so the shaders also apply under the DevKit, which turns compile-time replacement off.
      // Injected constants at space 1 / slot 4; the native shaders only use set 0.
      for (auto& [hash, shader] : custom_shaders) {
        if (shader.on_replace == nullptr && hash != TONEMAP_PIXEL_SHADER && hash != VIDEO_PIXEL_SHADER) continue;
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
      reshade::register_event<reshade::addon_event::draw>(OnDraw);
      reshade::register_event<reshade::addon_event::draw_indexed>(OnDrawIndexed);
      reshade::register_event<reshade::addon_event::destroy_resource>(OnDestroyResource);
      reshade::register_event<reshade::addon_event::init_swapchain>(OnInitSwapchain);
      reshade::register_event<reshade::addon_event::init_effect_runtime>(OnInitEffectRuntime);
      break;
    }
    case DLL_PROCESS_DETACH:
      if (addon_registered) {
        renodx::mods::shader::Use(reason, custom_shaders);
        renodx::utils::settings::Use(reason, &settings);
        renodx::utils::swapchain::Use(reason);
        reshade::unregister_event<reshade::addon_event::draw>(OnDraw);
        reshade::unregister_event<reshade::addon_event::draw_indexed>(OnDrawIndexed);
        reshade::unregister_event<reshade::addon_event::destroy_resource>(OnDestroyResource);
        reshade::unregister_event<reshade::addon_event::init_swapchain>(OnInitSwapchain);
        reshade::unregister_event<reshade::addon_event::init_effect_runtime>(OnInitEffectRuntime);
        reshade::unregister_addon(h_module);
      }
      break;
  }
  return TRUE;
}
