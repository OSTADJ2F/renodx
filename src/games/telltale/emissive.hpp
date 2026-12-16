/*
 * Copyright (C) 2024 Carlos Lopez
 * SPDX-License-Identifier: MIT
 */

// Batman highlight boosts, ported from Luma 1 (Luma-Batman main.cpp and emissive_auto.h). Batman titles, HDR only.
//
// Applied values: once per present, shader_injection.emissive_boost and .fx_highlight_boost are set to the user's value, or with Auto the
// boost for this display (the reference highlight on a 1000 nit / 203 nit display, moved to the same perceptual PQ position between paper
// white and the peak after the display rolloff). The Moon & Sky value is kept here and written per draw (see below).
//
// Emissive Boost glow mask: the bloom prefilter 0x82CC606A reads the full-res glow mask at t1. Its on_draw keeps that shader resource view
// for the frame and the bloom composite 0xECA88FA4 gets it at t5 for its draw (the previous t5 binding is restored afterwards). The state is
// reset at present.
//
// Sky 0xB15DACF2: the draw before the bloom prefilter is the scene sky (expanded); the same shader also paints the menu backdrop (and
// other surfaces in The Enemy Within) after it. Its on_draw writes shader_injection.sky_highlight_boost per draw: the applied value until
// the prefilter has drawn this frame, 1 (vanilla) afterwards.
//
// Wiring: call Install(&shaders) on the Batman custom shader table (it must hold the three hashes) and Use(fdw_reason) from DllMain.

#pragma once

#include <d3d11.h>
#include <wrl/client.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <format>
#include <functional>
#include <include/reshade.hpp>
#include <mutex>
#include <shared_mutex>
#include <utility>

#include "../../mods/shader.hpp"
#include "./settings.hpp"
#include "./shared.h"
#include "./title.hpp"

namespace telltale::emissive {

namespace internal {

constexpr uint32_t PREFILTER_HASH = 0x82CC606A;
constexpr uint32_t COMPOSITE_HASH = 0xECA88FA4;
constexpr uint32_t SKY_HASH = 0xB15DACF2;
constexpr UINT PREFILTER_GLOW_MASK_SLOT = 1;
constexpr UINT COMPOSITE_GLOW_MASK_SLOT = 5;

// Auto reference: the highlight scales were tuned on a 1000 nit display with a 203 nit paper white
constexpr double REFERENCE_PEAK_NITS = 1000.0;
constexpr double REFERENCE_WHITE_NITS = 203.0;
constexpr double REFERENCE_NEON_SCALE = 1.5;  // Neon brightness in paper whites, at Emissive Boost 1
constexpr double REFERENCE_EMISSIVE_SCALE = REFERENCE_NEON_SCALE * 2.0;
constexpr double REFERENCE_SKY_SCALE = 4.0;
constexpr double REFERENCE_FX_SCALE = 3.0;

struct FrameState {
  std::shared_mutex mutex;
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> glow_mask_view;
  bool prefilter_drawn = false;
  float applied_sky_boost = 1.f;
};
static FrameState frame_state;

// The composite's previous t5 binding, restored after its draw. Commands of one context run on one thread.
struct CompositeBinding {
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> previous_view;
  bool bound = false;
};
static thread_local CompositeBinding composite_binding;

// The immediate D3D11 context of the command list, or nullptr for any other API or a deferred context.
inline ID3D11DeviceContext* GetImmediateContext(reshade::api::command_list* cmd_list) {
  if (cmd_list->get_device()->get_api() != reshade::api::device_api::d3d11) return nullptr;
  auto* native_context = reinterpret_cast<ID3D11DeviceContext*>(static_cast<uintptr_t>(cmd_list->get_native()));
  if (native_context->GetType() != D3D11_DEVICE_CONTEXT_IMMEDIATE) return nullptr;
  return native_context;
}

inline void LogOnce(std::atomic_bool* logged, const std::string& message) {
  if (logged->exchange(true)) return;
  reshade::log::message(reshade::log::level::info, message.c_str());
}

// Display rolloff of final.hlsli / luma.hlsli (CInfinityRollOff, one channel, in paper whites): identity below the anchor, asymptotic to the peak.
inline double DisplayRolloff(double x, double peak, double strength) {
  const double anchor = (std::min)(1.0, 0.8 * peak);
  const double distance = x - anchor;
  if (distance <= 0.0) return x;
  const double shoulder = peak - anchor;
  const double inverse_position = shoulder / (strength * distance);
  const double flat_weight = std::exp2(-inverse_position);
  return (shoulder / ((strength * inverse_position) + flat_weight)) + anchor;
}

// The input that DisplayRolloff maps to y (below the peak), by bisection
inline double InverseDisplayRolloff(double y, double peak, double strength) {
  const double anchor = (std::min)(1.0, 0.8 * peak);
  if (y <= anchor) return y;
  double low = anchor;
  double high = 2.0;
  while (DisplayRolloff(high, peak, strength) < y && high < 1e6) {
    high *= 2.0;
  }
  for (int i = 0; i < 64; i++) {
    const double middle = 0.5 * (low + high);
    if (DisplayRolloff(middle, peak, strength) < y) {
      low = middle;
    } else {
      high = middle;
    }
  }
  return 0.5 * (low + high);
}

inline double NitsToPQ(double nits) {
  constexpr double M1 = 2610.0 / 16384.0;
  constexpr double M2 = 2523.0 / 4096.0 * 128.0;
  constexpr double C1 = 3424.0 / 4096.0;
  constexpr double C2 = 2413.0 / 4096.0 * 32.0;
  constexpr double C3 = 2392.0 / 4096.0 * 32.0;
  const double y = std::pow((std::max)(nits, 0.0) / 10000.0, M1);
  return std::pow((C1 + (C2 * y)) / (1.0 + (C3 * y)), M2);
}

inline double PQToNits(double pq) {
  constexpr double M1 = 2610.0 / 16384.0;
  constexpr double M2 = 2523.0 / 4096.0 * 128.0;
  constexpr double C1 = 3424.0 / 4096.0;
  constexpr double C2 = 2413.0 / 4096.0 * 32.0;
  constexpr double C3 = 2392.0 / 4096.0 * 32.0;
  const double p = std::pow((std::max)(pq, 0.0), 1.0 / M2);
  return 10000.0 * std::pow((std::max)(p - C1, 0.0) / (C2 - (C3 * p)), 1.0 / M1);
}

// A highlight at reference_scale paper whites (before the rolloff) on the reference display, as the scale that lands at the same perceptual
// position between paper white and the peak on this display. 1 stays 1, and a display with no headroom gets no boost.
inline double ScaleHighlightToDisplay(double reference_scale, double peak_nits, double white_nits, double strength) {
  if (reference_scale <= 1.0 || white_nits <= 0.0) return reference_scale;
  const double peak = peak_nits / white_nits;
  if (peak <= 1.001) return 1.0;
  constexpr double REFERENCE_PEAK = REFERENCE_PEAK_NITS / REFERENCE_WHITE_NITS;
  const double reference_nits = DisplayRolloff(reference_scale, REFERENCE_PEAK, strength) * REFERENCE_WHITE_NITS;
  const double reference_white_pq = NitsToPQ(REFERENCE_WHITE_NITS);
  const double position = (NitsToPQ(reference_nits) - reference_white_pq) / (NitsToPQ(REFERENCE_PEAK_NITS) - reference_white_pq);
  const double white_pq = NitsToPQ(white_nits);
  const double target_nits = PQToNits(white_pq + (position * (NitsToPQ(peak_nits) - white_pq)));
  return InverseDisplayRolloff(target_nits / white_nits, peak, strength);
}

// Per present: drops the frame's glow mask and prefilter flag, and sets the applied boosts.
inline void OnPresent(
    reshade::api::command_queue* /*queue*/,
    reshade::api::swapchain* /*swapchain*/,
    const reshade::api::rect* /*source_rect*/,
    const reshade::api::rect* /*dest_rect*/,
    uint32_t /*dirty_rect_count*/,
    const reshade::api::rect* /*dirty_rects*/) {
  // The scene's paper white, as in the display rolloff (final.hlsli: peak / diffuse white); the UI white does not limit scene highlights
  const double peak_nits = shader_injection.peak_white_nits;
  const double white_nits = shader_injection.diffuse_white_nits;
  const double strength = (std::max)(shader_injection.highlights_rolloff_strength, 0.6f);

  // The user's value, or with Auto the reference highlight scaled to this display (divided by its neon scale for the emissive boost)
  const auto applied_boost = [&](const renodx::utils::settings::Setting& user, const renodx::utils::settings::Setting& auto_switch,
                                 double reference_scale, double reference_divisor, float max_boost) {
    if (auto_switch.GetValue() == 0.f) return user.GetValue();
    const double boost = ScaleHighlightToDisplay(reference_scale, peak_nits, white_nits, strength) / reference_divisor;
    return static_cast<float>(std::clamp(boost, 1.0, static_cast<double>(max_boost)));
  };
  const float emissive = applied_boost(*emissive_boost_setting, *emissive_boost_auto_setting, REFERENCE_EMISSIVE_SCALE, REFERENCE_NEON_SCALE, 4.f);
  const float sky = applied_boost(*sky_boost_setting, *sky_boost_auto_setting, REFERENCE_SKY_SCALE, 1.0, 8.f);
  const float fx = applied_boost(*fx_boost_setting, *fx_boost_auto_setting, REFERENCE_FX_SCALE, 1.0, 8.f);

  shader_injection.emissive_boost = emissive;
  shader_injection.fx_highlight_boost = fx;

  bool sky_changed = false;
  {
    const std::unique_lock lock(frame_state.mutex);
    frame_state.glow_mask_view.Reset();
    frame_state.prefilter_drawn = false;
    sky_changed = (frame_state.applied_sky_boost != sky);
    frame_state.applied_sky_boost = sky;
  }

  static float logged_emissive = 0.f;
  static float logged_fx = 0.f;
  if (sky_changed || logged_emissive != emissive || logged_fx != fx) {
    logged_emissive = emissive;
    logged_fx = fx;
    reshade::log::message(
        reshade::log::level::info,
        std::format("telltale: applied boosts emissive={:.2f} sky={:.2f} fx={:.2f} (peak {:.0f} nits, white {:.0f} nits, rolloff strength {:.2f})",
                    emissive, sky, fx, peak_nits, white_nits, strength)
            .c_str());
  }
}

// Wraps the shader's on_draw (the title's logging callback) so the callback here runs after it.
inline void ChainOnDraw(renodx::mods::shader::CustomShaders* shaders, uint32_t hash,
                        std::function<bool(reshade::api::command_list*)> on_draw,
                        std::function<void(reshade::api::command_list*)> on_drawn = nullptr) {
  auto& shader = shaders->at(hash);
  shader.on_draw = [previous = shader.on_draw, on_draw = std::move(on_draw)](reshade::api::command_list* cmd_list) {
    if (previous != nullptr && !previous(cmd_list)) return false;
    return on_draw(cmd_list);
  };
  shader.on_drawn = std::move(on_drawn);
}

}  // namespace internal

inline void Install(renodx::mods::shader::CustomShaders* shaders) {
  // Prefilter: keeps the glow mask the game bound at t1 for this frame's composite, and marks the scene sky as drawn
  internal::ChainOnDraw(shaders, internal::PREFILTER_HASH, [](reshade::api::command_list* cmd_list) {
    if (!IsHdrOutput()) return true;
    auto* native_context = internal::GetImmediateContext(cmd_list);
    if (native_context == nullptr) return true;

    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> glow_mask_view;
    native_context->PSGetShaderResources(internal::PREFILTER_GLOW_MASK_SLOT, 1u, glow_mask_view.GetAddressOf());
    {
      const std::unique_lock lock(internal::frame_state.mutex);
      internal::frame_state.glow_mask_view = glow_mask_view;
      internal::frame_state.prefilter_drawn = true;
    }
    static std::atomic_bool logged_mask = false;
    static std::atomic_bool logged_missing = false;
    if (glow_mask_view != nullptr) {
      internal::LogOnce(&logged_mask, "telltale: emissive: prefilter drew, glow mask view captured from t1");
    } else {
      internal::LogOnce(&logged_missing, "telltale: emissive: prefilter drew but t1 holds no glow mask view");
    }
    return true;
  });

  // Composite: binds the captured glow mask at t5 for the draw
  internal::ChainOnDraw(
      shaders, internal::COMPOSITE_HASH,
      [](reshade::api::command_list* cmd_list) {
        if (!IsHdrOutput() || shader_injection.emissive_boost <= 1.f) return true;
        auto* native_context = internal::GetImmediateContext(cmd_list);
        if (native_context == nullptr) return true;

        Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> glow_mask_view;
        {
          const std::shared_lock lock(internal::frame_state.mutex);
          glow_mask_view = internal::frame_state.glow_mask_view;
        }
        static std::atomic_bool logged_bound = false;
        static std::atomic_bool logged_missing = false;
        if (glow_mask_view == nullptr) {
          internal::LogOnce(&logged_missing, "telltale: emissive: composite drew with no captured glow mask (no Emissive Boost this frame)");
          return true;
        }

        native_context->PSGetShaderResources(internal::COMPOSITE_GLOW_MASK_SLOT, 1u, internal::composite_binding.previous_view.ReleaseAndGetAddressOf());
        ID3D11ShaderResourceView* const views[] = {glow_mask_view.Get()};
        native_context->PSSetShaderResources(internal::COMPOSITE_GLOW_MASK_SLOT, 1u, views);
        internal::composite_binding.bound = true;
        internal::LogOnce(&logged_bound, "telltale: emissive: composite drew with the glow mask bound at t5");
        return true;
      },
      [](reshade::api::command_list* cmd_list) {
        if (!internal::composite_binding.bound) return;
        internal::composite_binding.bound = false;
        auto* native_context = internal::GetImmediateContext(cmd_list);
        if (native_context != nullptr) {
          ID3D11ShaderResourceView* const views[] = {internal::composite_binding.previous_view.Get()};
          native_context->PSSetShaderResources(internal::COMPOSITE_GLOW_MASK_SLOT, 1u, views);
        }
        internal::composite_binding.previous_view.Reset();
      });

  // Sky: expands only while the bloom prefilter has not drawn this frame
  internal::ChainOnDraw(shaders, internal::SKY_HASH, [](reshade::api::command_list* /*cmd_list*/) {
    bool prefilter_drawn = false;
    float applied_sky_boost = 1.f;
    {
      const std::shared_lock lock(internal::frame_state.mutex);
      prefilter_drawn = internal::frame_state.prefilter_drawn;
      applied_sky_boost = internal::frame_state.applied_sky_boost;
    }
    shader_injection.sky_highlight_boost = prefilter_drawn ? 1.f : applied_sky_boost;

    static std::atomic_bool logged_scene = false;
    static std::atomic_bool logged_menu = false;
    if (prefilter_drawn) {
      internal::LogOnce(&logged_menu, "telltale: emissive: sky drew after the bloom prefilter (not expanded)");
    } else {
      internal::LogOnce(&logged_scene,
                        std::format("telltale: emissive: sky drew before the bloom prefilter (expand x{:.2f})", applied_sky_boost));
    }
    return true;
  });
}

inline void Use(DWORD fdw_reason) {
  if (CurrentTitle() != Title::BATMAN_S1 && CurrentTitle() != Title::BATMAN_S2) return;
  switch (fdw_reason) {
    case DLL_PROCESS_ATTACH:
      reshade::register_event<reshade::addon_event::present>(internal::OnPresent);
      break;
    case DLL_PROCESS_DETACH:
      reshade::unregister_event<reshade::addon_event::present>(internal::OnPresent);
      break;
  }
}

}  // namespace telltale::emissive
