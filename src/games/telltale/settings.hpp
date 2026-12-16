/*
 * Copyright (C) 2024 Carlos Lopez
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <format>
#include <mutex>

#include <include/reshade.hpp>

#include "../../mods/swapchain.hpp"
#include "../../utils/mutex.hpp"
#include "../../utils/settings.hpp"
#include "../../utils/swapchain.hpp"
#include "./dlaa_switch.hpp"
#include "./features.hpp"
#include "./shared.h"
#include "./title.hpp"

namespace telltale {

static ShaderInjectData shader_injection;

static renodx::utils::settings::Setting* const peak_brightness_setting = new renodx::utils::settings::Setting{
    .key = "ToneMapPeakNits",
    .binding = &shader_injection.peak_white_nits,
    .default_value = 1000.f,
    .can_reset = false,
    .label = "Peak Brightness",
    .section = "Tone Mapping",
    .tooltip = "Sets the value of peak white in nits",
    .min = 48.f,
    .max = 4000.f,
};

static renodx::utils::settings::Setting* const display_output_setting = new renodx::utils::settings::Setting{
    .key = "DisplayOutput",
    .binding = &shader_injection.display_mode,
    .value_type = renodx::utils::settings::SettingValueType::INTEGER,
    .default_value = 1.f,
    .label = "Display Output",
    .section = "Display Output",
    .tooltip = "HDR10 for an HDR display, SDR for the game's original sRGB output.",
    .labels = {"SDR", "HDR10"},
    .on_change_value = [](float previous, float current) {
      renodx::mods::swapchain::SetColorSpace(
          (current == 1.f) ? reshade::api::color_space::hdr10_st2084 : reshade::api::color_space::srgb_nonlinear);
    },
    .is_global = true,
};

static bool IsHdrOutput() { return shader_injection.display_mode == 1.f; }

// Batman highlight boosts (ported from Luma 1). Each has a user value and an Auto switch (the boost scaled to the display's peak and paper white).
// Neither setting is bound to the shader injection: emissive.hpp writes the applied value to shader_injection once per present.
static renodx::utils::settings::Setting* const emissive_boost_auto_setting = new renodx::utils::settings::Setting{
    .key = "EmissiveBoostAuto",
    .value_type = renodx::utils::settings::SettingValueType::BOOLEAN,
    .default_value = 1.f,
    .label = "Emissive Boost Auto",
    .section = "Batman",
    .tooltip = "HDR only. Auto scales the boost to your Peak Brightness so glowing materials keep the same relative brightness (2.0 at 1000 nits). Default on.",
    .is_enabled = &IsHdrOutput,
};
static renodx::utils::settings::Setting* const emissive_boost_setting = new renodx::utils::settings::Setting{
    .key = "EmissiveBoost",
    .default_value = 2.0f,
    .label = "Emissive Boost",
    .section = "Batman",
    .tooltip = "HDR only. Brightens glowing materials (neon, signs, lamps) using the game's per material glow mask. 1 = vanilla. Default 2. Used when Auto is off.",
    .min = 1.f,
    .max = 4.0f,
    .format = "%.2f",
    .is_enabled = []() { return IsHdrOutput() && emissive_boost_auto_setting->GetValue() == 0.f; },
};
static renodx::utils::settings::Setting* const sky_boost_auto_setting = new renodx::utils::settings::Setting{
    .key = "SkyHighlightBoostAuto",
    .value_type = renodx::utils::settings::SettingValueType::BOOLEAN,
    .default_value = 1.f,
    .label = "Moon & Sky Highlights Auto",
    .section = "Batman",
    .tooltip = "HDR only. Auto scales the boost to your Peak Brightness (4x paper white at 1000 nits). Default on.",
    .is_enabled = &IsHdrOutput,
};
static renodx::utils::settings::Setting* const sky_boost_setting = new renodx::utils::settings::Setting{
    .key = "SkyHighlightBoost",
    .default_value = 4.0f,
    .label = "Moon & Sky Highlights",
    .section = "Batman",
    .tooltip = "HDR only. Expands the brightest sky texels (the moon) above paper white and gives them a bloom glow. 1 = vanilla. Default 4. Used when Auto is off.",
    .min = 1.f,
    .max = 8.0f,
    .format = "%.2f",
    .is_enabled = []() { return IsHdrOutput() && sky_boost_auto_setting->GetValue() == 0.f; },
};
static renodx::utils::settings::Setting* const fx_boost_auto_setting = new renodx::utils::settings::Setting{
    .key = "FXHighlightBoostAuto",
    .value_type = renodx::utils::settings::SettingValueType::BOOLEAN,
    .default_value = 1.f,
    .label = "FX Highlights Auto",
    .section = "Batman",
    .tooltip = "HDR only. Auto scales the boost to your Peak Brightness (3x paper white at 1000 nits). Default on.",
    .is_enabled = &IsHdrOutput,
};
static renodx::utils::settings::Setting* const fx_boost_setting = new renodx::utils::settings::Setting{
    .key = "FXHighlightBoost",
    .default_value = 3.0f,
    .label = "FX Highlights",
    .section = "Batman",
    .tooltip = "HDR only. Expands the brightest texels of particles and effects (fire, sparks, light glows) above paper white; dim smoke and dust stay as they are. 1 = vanilla. Default 3. Used when Auto is off.",
    .min = 1.f,
    .max = 8.0f,
    .format = "%.2f",
    .is_enabled = []() { return IsHdrOutput() && fx_boost_auto_setting->GetValue() == 0.f; },
};

// Add new settings here. addon.cpp only calls UseSettings().
static renodx::utils::settings::Settings settings = {
    peak_brightness_setting,
    new renodx::utils::settings::Setting{
        .key = "ToneMapGameNits",
        .binding = &shader_injection.diffuse_white_nits,
        .default_value = 203.f,
        .label = "Game Brightness",
        .section = "Tone Mapping",
        .tooltip = "Sets the value of 100% white in nits",
        .min = 48.f,
        .max = 500.f,
        .is_enabled = &IsHdrOutput,
    },
    new renodx::utils::settings::Setting{
        .key = "ToneMapUINits",
        .binding = &shader_injection.graphics_white_nits,
        .default_value = 203.f,
        .label = "UI Brightness",
        .section = "Tone Mapping",
        .tooltip = "Sets the brightness of UI and HUD elements in nits. HDR only (the UI is drawn on its own layer and blended over the scene).",
        .min = 48.f,
        .max = 500.f,
        .is_enabled = &IsHdrOutput,
    },
};

// DLSS section (Batman only). The values live in features.hpp; dlaa.hpp reads them. DLAA is greyed out when nvngx_dlss.dll is missing or the
// adapter does not support DLSS, but never while it is on, so it can still be turned off.
static void AddDlssSettings() {
  static constexpr const char* SECTION = "DLSS";
  settings.push_back(new renodx::utils::settings::Setting{
      .key = "DLAA",
      .binding = &features::dlaa,
      .value_type = renodx::utils::settings::SettingValueType::BOOLEAN,
      .default_value = 0.f,
      .label = "DLAA",
      .section = SECTION,
      .tooltip = "NVIDIA DLAA anti-aliasing at native resolution (RTX cards). Replaces the game's SMAA. Needs nvngx_dlss.dll next to the game exe.",
      .is_enabled = []() { return dlaa::IsDlaaAvailable() || features::dlaa != 0.f; },
  });
  settings.push_back(new renodx::utils::settings::Setting{
      .key = "DLAAPreset",
      .binding = &features::dlaa_preset,
      .value_type = renodx::utils::settings::SettingValueType::INTEGER,
      .default_value = 0.f,
      .label = "DLAA Model",
      .section = SECTION,
      .tooltip = "DLSS model preset. Default lets NVIDIA pick (K, the transformer model, for DLAA). E and F are the older CNN models (much cheaper, "
                 "softer, more ghosting; deprecated by NVIDIA). J has slightly less ghosting than K but more flicker. L and M are the heavier 2nd-gen "
                 "transformer models.",
      .labels = {"Default", "E", "F", "J", "K", "L", "M"},
      .is_enabled = []() { return features::dlaa != 0.f; },
  });
  settings.push_back(new renodx::utils::settings::Setting{
      .key = "DLSSSharpness",
      .binding = &features::rcas_sharpness,
      .default_value = 0.5f,
      .label = "Sharpness",
      .section = SECTION,
      .tooltip = "AMD RCAS sharpening applied after DLAA. 0 = off. Not applied without DLAA.",
      .min = 0.f,
      .max = 1.f,
      .format = "%.2f",
      .is_enabled = []() { return features::dlaa != 0.f; },
  });
}

// Settings and fixed values that depend on the title. Called once on attach, before the settings are loaded.
static void AddTitleSettings(Title title) {
  const bool is_batman = (title == Title::BATMAN_S1 || title == Title::BATMAN_S2);

  settings.insert(settings.begin(), display_output_setting);
  settings.push_back(new renodx::utils::settings::Setting{
      .key = "VanillaHueRestore",
      .binding = &shader_injection.vanilla_hue_restore,
      .default_value = 1.f,
      .label = "Vanilla Hue Restore",
      .section = "Tonemap",
      .tooltip = "How closely bright highlights keep the colors of the original game. 1 matches the vanilla hues, 0 shows the raw HDR colors. Default 1.",
      .min = 0.f,
      .max = 1.f,
      .format = "%.2f",
      .is_enabled = &IsHdrOutput,
  });
  settings.push_back(new renodx::utils::settings::Setting{
      .key = "HighlightsRolloffStrength",
      .binding = &shader_injection.highlights_rolloff_strength,
      .default_value = 1.f,
      .label = "Highlight Rolloff",
      .section = "HDR Highlights",
      .tooltip = "How gently the brightest highlights are eased into your display's peak brightness. Higher is softer and starts earlier, lower keeps more punch near the peak. Default 1.",
      .min = 0.6f,
      .max = 4.f,
      .format = "%.2f",
      .is_enabled = &IsHdrOutput,
  });
  if (is_batman) {
    settings.push_back(new renodx::utils::settings::Setting{
        .key = "HighlightsRolloffMode",
        .binding = &shader_injection.highlights_rolloff_mode,
        .value_type = renodx::utils::settings::SettingValueType::INTEGER,
        .default_value = 1.f,
        .label = "Rolloff Mode",
        .section = "HDR Highlights",
        .tooltip = "Max Channel keeps the hue and saturation of bright colors. Per Channel desaturates very bright colors toward white, like film.",
        .labels = {"Max Channel (keeps hue)", "Per Channel (vanilla-like)"},
        .is_enabled = &IsHdrOutput,
    });
  }
  if (is_batman) AddDlssSettings();
  // Bloom (ported from Luma 1). The bloom passes run the vanilla code in SDR, so every bloom control is HDR only.
  if (is_batman) {
    settings.push_back(new renodx::utils::settings::Setting{
        .key = "BloomHDRRange",
        .binding = &shader_injection.bloom_hdr_range,
        .default_value = 0.f,
        .label = "HDR Range",
        .section = "Bloom",
        .tooltip = "HDR only. 0 = vanilla bloom range (bright sources clamped like the original 8 bit buffers), 1 = uncapped HDR bloom. In between, a soft shoulder.",
        .min = 0.f,
        .max = 1.f,
        .format = "%.2f",
        .is_enabled = &IsHdrOutput,
    });
    settings.push_back(new renodx::utils::settings::Setting{
        .key = "BloomStrength",
        .binding = &shader_injection.bloom_strength,
        .default_value = 1.f,
        .label = "Strength",
        .section = "Bloom",
        .tooltip = "HDR only. Bloom intensity multiplier applied on top of the vanilla bloom result. 1 = vanilla. Default 1.",
        .min = 0.f,
        .max = 2.f,
        .format = "%.2f",
        .is_enabled = &IsHdrOutput,
    });
    settings.push_back(new renodx::utils::settings::Setting{
        .key = "BloomWideBlur",
        .binding = &shader_injection.bloom_wide_blur,
        .value_type = renodx::utils::settings::SettingValueType::BOOLEAN,
        .default_value = 0.f,
        .label = "Wide Blur",
        .section = "Bloom",
        .tooltip = "HDR only. Wider, softer 9 tap gaussian glow instead of the game's 5 tap blur.",
        .is_enabled = &IsHdrOutput,
    });
    // Highlight boosts (section "Batman"): the user value is read by emissive.hpp, which writes the applied value to shader_injection
    settings.push_back(emissive_boost_setting);
    settings.push_back(emissive_boost_auto_setting);
    settings.push_back(sky_boost_setting);
    settings.push_back(sky_boost_auto_setting);
    settings.push_back(fx_boost_setting);
    settings.push_back(fx_boost_auto_setting);
  } else {
    settings.push_back(new renodx::utils::settings::Setting{
        .key = "BloomMatchVanilla",
        .binding = &shader_injection.bloom_match_vanilla,
        .value_type = renodx::utils::settings::SettingValueType::BOOLEAN,
        .default_value = 1.f,
        .label = "Match Vanilla Intensity",
        .section = "Bloom",
        .tooltip = "HDR only. On: bloom looks like the original game (the bloom source is clamped to 1 and the bloom result to 2, like the original 8 bit buffers). Off: very bright lights and highlights bloom more strongly in HDR. Default on.",
        .is_enabled = &IsHdrOutput,
    });
  }
  settings.push_back(new renodx::utils::settings::Setting{
      .key = "Dithering",
      .binding = &shader_injection.dithering,
      .value_type = renodx::utils::settings::SettingValueType::BOOLEAN,
      .default_value = 1.f,
      .label = "Dithering",
      .section = "SDR Output",
      .tooltip = "Hides color banding in dark gradients.",
      .is_enabled = []() { return !IsHdrOutput(); },
  });
  settings.push_back(new renodx::utils::settings::Setting{
      .key = "SDRTonemap",
      .binding = &shader_injection.sdr_tonemap,
      .value_type = renodx::utils::settings::SettingValueType::BOOLEAN,
      .default_value = 0.f,
      .label = "SDR Tonemap",
      .section = "SDR Output",
      .tooltip = "Keeps detail in bright highlights by easing them into white instead of clipping them like the original game. Default off (vanilla).",
      .is_enabled = []() { return !IsHdrOutput(); },
  });

  // What the shaders read for a feature the title has no setting for: the feature off (Luma's WriteFixedValues)
  shader_injection.title = static_cast<float>(static_cast<int>(title));
  if (!is_batman) {
    shader_injection.highlights_rolloff_mode = 1.f;  // The Walking Dead: fixed per channel
  }
  if (is_batman) {
    shader_injection.bloom_match_vanilla = 0.f;
  } else {
    shader_injection.bloom_hdr_range = 0.f;
    shader_injection.bloom_strength = 1.f;
    shader_injection.bloom_wide_blur = 0.f;
  }
  shader_injection.emissive_boost = 1.f;
  shader_injection.sky_highlight_boost = 1.f;
  shader_injection.fx_highlight_boost = 1.f;
}

// The first swapchain can be created before DXGI reports the HDR output, so retry on later presents.
static void OnPresentDetectPeak(
    reshade::api::command_queue* queue,
    reshade::api::swapchain* swapchain,
    const reshade::api::rect* source_rect,
    const reshade::api::rect* dest_rect,
    uint32_t dirty_rect_count,
    const reshade::api::rect* dirty_rects) {
  static std::atomic_bool peak_detected = false;
  static std::atomic_uint32_t present_count = 0;
  static constexpr uint32_t RETRY_INTERVAL_PRESENTS = 60;
  static constexpr uint32_t FRAME_INDEX_WRAP = 1u << 20;
  static std::atomic_uint32_t frame_count = 0;

  shader_injection.frame_index = static_cast<float>(frame_count.fetch_add(1) % FRAME_INDEX_WRAP);

  if (peak_detected.load()) return;
  if ((present_count.fetch_add(1) % RETRY_INTERVAL_PRESENTS) != 0) return;

  const auto peak = renodx::utils::swapchain::GetPeakNits(swapchain);
  if (!peak.has_value()) return;
  if (peak_detected.exchange(true)) return;

  const float detected_peak = std::clamp(peak.value(), peak_brightness_setting->min, peak_brightness_setting->max);
  {
    const std::unique_lock lock(renodx::utils::mutex::global_mutex);
    const bool was_using_default = peak_brightness_setting->IsUsingDefault();
    peak_brightness_setting->default_value = detected_peak;
    peak_brightness_setting->can_reset = true;
    if (was_using_default) {
      peak_brightness_setting->Set(detected_peak)->Write();
    }
  }
  reshade::log::message(reshade::log::level::info, std::format("telltale: detected display peak {} nits", detected_peak).c_str());
}

static void UseSettings(DWORD fdw_reason) {
  switch (fdw_reason) {
    case DLL_PROCESS_ATTACH:
      AddTitleSettings(CurrentTitle());
      reshade::register_event<reshade::addon_event::present>(OnPresentDetectPeak);
      break;
    case DLL_PROCESS_DETACH:
      reshade::unregister_event<reshade::addon_event::present>(OnPresentDetectPeak);
      break;
  }
  renodx::utils::settings::Use(fdw_reason, &settings);
  if (fdw_reason == DLL_PROCESS_ATTACH) {
    // The saved output mode is loaded now; the swapchain isn't created yet
    renodx::mods::swapchain::SetColorSpace(
        IsHdrOutput() ? reshade::api::color_space::hdr10_st2084 : reshade::api::color_space::srgb_nonlinear);
  }
}

}  // namespace telltale
