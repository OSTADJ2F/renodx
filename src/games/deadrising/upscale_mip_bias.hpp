/*
 * Copyright (C) 2026 Carlos Lopez
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include <include/reshade.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <format>
#include <mutex>
#include <unordered_map>
#include <vector>

#include "./mv_capture.hpp"
#include "./upscale_patch.hpp"

// DLSS Programming Guide 3.5: material samplers get DlssMipLevelBias = NativeBias + log2(R.w / S.w) - 1 while the scene renders at R. FSR2 guide "Mipmap biasing":
// mipBias = log2(render / display) - 1.0, the same formula, so one bias serves both upscalers. The game's
// samplers are created before R is known, so the bias is applied at bind time: a sampler that OnCreateSampler's filter selects is tracked, and
// while an upscaler is active in the scene phase the sampler a push_descriptors event binds is swapped for a cached clone with the shifted bias
// (the event runs after the engine's PSSetSamplers, so the swap is a second native bind through cmd_list->push_descriptors).
namespace deadrising_upscale {

namespace internal {

inline thread_local bool creating_mip_clone = false;  // our own create_sampler / init_sampler must not be filtered or tracked
inline thread_local bool rebinding_samplers = false;  // keeps our own push from re-entering the handler
inline std::mutex mip_bias_mutex;
inline std::unordered_map<uint64_t, reshade::api::sampler_desc> mip_tracked;  // sampler handle -> creation desc (with the selected bias)
inline std::unordered_map<uint64_t, reshade::api::sampler> mip_clones;        // sampler handle -> clone for mip_clone_bias (handle 0: creation failed)
inline std::atomic<bool> mip_clones_exist = false;
inline float mip_clone_bias = 0.f;
inline bool mip_substitution_logged = false;
constexpr uint32_t MAX_SAMPLER_SLOTS = 16;

inline bool IsMipBiasSampler(const reshade::api::sampler_desc& desc) {
  const auto is_wrap = [](reshade::api::texture_address_mode mode) {
    return mode == reshade::api::texture_address_mode::wrap || mode == reshade::api::texture_address_mode::mirror;
  };
  return (is_wrap(desc.address_u) || is_wrap(desc.address_v))
         && (desc.filter == reshade::api::filter_mode::anisotropic || desc.filter == reshade::api::filter_mode::min_mag_mip_linear);
}

// Clones are destroyed outside the lock: destroy_sampler re-enters OnDestroySampler.
inline void DestroyMipClones(reshade::api::device* device, std::vector<reshade::api::sampler>* clones) {
  creating_mip_clone = true;
  for (const reshade::api::sampler clone : *clones) device->destroy_sampler(clone);
  creating_mip_clone = false;
}

}  // namespace internal

inline void OnInitSampler(reshade::api::device*, const reshade::api::sampler_desc& desc, reshade::api::sampler sampler) {
  if (internal::creating_mip_clone || !internal::IsMipBiasSampler(desc)) return;
  const std::scoped_lock lock(internal::mip_bias_mutex);
  internal::mip_tracked[sampler.handle] = desc;
}

inline void OnDestroySampler(reshade::api::device* device, reshade::api::sampler sampler) {
  if (internal::creating_mip_clone) return;
  std::vector<reshade::api::sampler> clones;
  {
    const std::scoped_lock lock(internal::mip_bias_mutex);
    if (internal::mip_tracked.erase(sampler.handle) == 0) return;
    const auto clone = internal::mip_clones.find(sampler.handle);
    if (clone == internal::mip_clones.end()) return;
    if (clone->second.handle != 0) clones.push_back(clone->second);
    internal::mip_clones.erase(clone);
  }
  internal::DestroyMipClones(device, &clones);
}

inline void OnMipBiasDestroyDevice(reshade::api::device* device) {
  std::vector<reshade::api::sampler> clones;
  {
    const std::scoped_lock lock(internal::mip_bias_mutex);
    for (const auto& [original, clone] : internal::mip_clones) {
      if (clone.handle != 0) clones.push_back(clone);
    }
    internal::mip_clones.clear();
    internal::mip_tracked.clear();
    internal::mip_clones_exist.store(false);
  }
  internal::DestroyMipClones(device, &clones);
}

// push_descriptors on the render thread: sampler binds in the scene phase of an active upscaler get the shifted-bias clones.
inline void OnMipBiasPushDescriptors(reshade::api::command_list* cmd_list, reshade::api::shader_stage stages, reshade::api::pipeline_layout layout,
                                     uint32_t param_index, const reshade::api::descriptor_table_update& update) {
  using namespace internal;
  if (rebinding_samplers || update.type != reshade::api::descriptor_type::sampler || update.count == 0 || update.descriptors == nullptr
      || !deadrising_mv::internal::LatchRenderThread()) {
    return;
  }
  reshade::api::device* device = cmd_list->get_device();
  const bool active = scaling_active.load(std::memory_order_relaxed);
  if (!active && !mip_clones_exist.load(std::memory_order_relaxed)) return;

  std::array<reshade::api::sampler, MAX_SAMPLER_SLOTS> samplers = {};
  const uint32_t count = std::min(update.count, MAX_SAMPLER_SLOTS);
  std::copy_n(static_cast<const reshade::api::sampler*>(update.descriptors), count, samplers.begin());
  bool substituted = false;
  std::vector<reshade::api::sampler> stale;
  {
    const std::scoped_lock lock(mip_bias_mutex);
    const RenderSize render = CurrentRenderSize();
    const RenderSize screen = CurrentScreenSize();
    const float bias = (active ? std::log2(static_cast<float>(render.width) / static_cast<float>(screen.width)) - 1.f : 0.f);
    if (!active || bias != mip_clone_bias) {
      for (const auto& [original, clone] : mip_clones) {
        if (clone.handle != 0) stale.push_back(clone);
      }
      if (active || !stale.empty()) {
        Log(reshade::log::level::info, std::format("mip bias {} (R {}x{}, S {}x{}): {} clone sampler(s) dropped", (active ? std::format("{:.3f} applied to material samplers", bias) : "off"),
                                                   render.width, render.height, screen.width, screen.height, stale.size()));
      }
      mip_clones.clear();
      mip_clones_exist.store(false);
      mip_clone_bias = bias;
    }
    if (active && phase.load(std::memory_order_relaxed) == Phase::kScene) {
      for (uint32_t i = 0; i < count; i++) {
        const auto tracked = mip_tracked.find(samplers[i].handle);
        if (tracked == mip_tracked.end()) continue;
        auto clone = mip_clones.find(samplers[i].handle);
        if (clone == mip_clones.end()) {
          reshade::api::sampler_desc desc = tracked->second;
          desc.mip_lod_bias = bias;  // the upscaler bias replaces the Texture Sharpness bias (user decision); anisotropy is kept
          reshade::api::sampler created = {0u};
          creating_mip_clone = true;
          device->create_sampler(desc, &created);
          creating_mip_clone = false;
          clone = mip_clones.emplace(samplers[i].handle, created).first;
          mip_clones_exist.store(true);
        }
        if (clone->second.handle == 0) continue;
        if (!mip_substitution_logged) {
          mip_substitution_logged = true;
          Log(reshade::log::level::info, std::format("mip bias: first substituted sampler {:#x} -> {:#x}, bias {:.3f} replaced by {:.3f}", samplers[i].handle, clone->second.handle, tracked->second.mip_lod_bias, bias));
        }
        samplers[i] = clone->second;
        substituted = true;
      }
    }
  }
  DestroyMipClones(device, &stale);
  if (!substituted) return;
  rebinding_samplers = true;
  reshade::api::descriptor_table_update modified = update;
  modified.count = count;
  modified.descriptors = samplers.data();
  cmd_list->push_descriptors(stages, layout, param_index, modified);
  rebinding_samplers = false;
}

}  // namespace deadrising_upscale
