/*
 * Copyright (C) 2024 Carlos Lopez
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include <windows.h>

#include <include/reshade.hpp>

#include <embed/shaders.h>

#include <atomic>
#include <cstdint>
#include <format>
#include <mutex>
#include <shared_mutex>

#include "../../mods/shader.hpp"
#include "../../utils/constants.hpp"
#include "../../utils/data.hpp"
#include "../../utils/hash.hpp"
#include "../../utils/pipeline.hpp"
#include "../../utils/shader.hpp"
#include "../../utils/state.hpp"
#include "./title.hpp"

// Groundwork for create-time patches that need the mod's settings (gate G4). A pixel shader whose bytecode a create callback changes
// is not in the mod's hash-listed shader table, so RenoDX never pushes the injection buffer (cbuffer b13) for its draws. This module
// binds it itself: the patcher calls RequestSettingsBuffer(patched_code) from its create callback, the pipeline created from that
// bytecode is flagged at init_pipeline, and every draw that has a flagged pixel pipeline bound pushes the injection data first
// (renodx::utils::constants::PushShaderInjections, the same call the shader mod makes for listed shaders). On D3D11 the push lands in
// ReShade's per-slot push constant buffer, which stays bound until something replaces it, so the data is current for that draw.
//
// Dev test (ReShade.ini): [renodx-telltale-dev] PatchConstantsTest=1 replaces the bloom blur pixel shader 0x2E83510E with
// bloom_blur_test.ps_5_x.hlsl, its vanilla math tinted by peak_white_nits / 10000. Default 0. Read once at attach. The test skips a hash
// the current title registers as a mod shader (Batman registers the blur, so the test only runs on The Walking Dead).
//
// Call Use(fdw_reason) from DllMain after renodx::mods::shader::Use (state tracking and the injection layout come from it, and its
// shader hashes must see the bytecode the game passed) and before telltale::light_cap::Use (so a hash check here sees unpatched bytes).
namespace telltale::patch_constants {

namespace internal {

constexpr const char* CONFIG_SECTION = "renodx-telltale-dev";
constexpr const char* CONFIG_KEY = "PatchConstantsTest";
constexpr uint32_t BLOOM_BLUR_SHADER_HASH = 0x2E83510E;

static bool registered = false;
static bool test_enabled = false;

// Pipeline handles whose pixel shader needs the settings buffer. Written from shader creation threads, read on the render thread.
static renodx::utils::data::ParallelFlatHashMap<uint64_t, const char*, std::shared_mutex> flagged_pipelines;
static std::atomic_uint32_t flagged_count = 0;

// The create callback and init_pipeline of one shader run back to back on the same thread (ReShade's D3D11 device hook).
static thread_local const void* pending_patched_code = nullptr;
static thread_local const char* pending_reason = "";
static thread_local const char* reason_override = nullptr;

static std::atomic_bool seen_logged = false;
static std::atomic_bool substituted_logged = false;
static std::atomic_bool first_draw_logged = false;
static std::atomic_bool failure_logged = false;

}  // namespace internal

// Call from a create callback after changing a pixel shader's bytecode. patched_code is the pointer left in the shader_desc; the
// pipeline created from it gets the settings buffer on every draw. reason names the patch (logged at the first such draw).
inline void RequestSettingsBuffer(const void* patched_code, const char* reason) {
  internal::pending_patched_code = patched_code;
  internal::pending_reason = internal::reason_override != nullptr ? internal::reason_override : reason;
  internal::reason_override = nullptr;
}

// Replaces the reason of the next RequestSettingsBuffer on this thread (the patcher calls this before its caller requests the buffer, so a
// second recipe can flag its pipelines with its own name). Consumed by that request.
inline void OverrideNextReason(const char* reason) {
  internal::reason_override = reason;
}

// The reason a bound pixel pipeline was flagged with (RequestSettingsBuffer), or nullptr when it was not (or no pixel pipeline is bound).
inline const char* GetFlaggedReason(reshade::api::command_list* cmd_list) {
  if (internal::flagged_count.load(std::memory_order_relaxed) == 0u) return nullptr;

  const auto pipeline = renodx::utils::state::GetBoundShaderPipeline(cmd_list, reshade::api::pipeline_stage::pixel_shader);
  if (pipeline.handle == 0u) return nullptr;
  const char* reason = nullptr;
  internal::flagged_pipelines.if_contains(pipeline.handle, [&reason](const auto& entry) { reason = entry.second; });
  return reason;
}

namespace internal {

static bool OnCreatePipeline(
    reshade::api::device* device,
    reshade::api::pipeline_layout layout,
    uint32_t subobject_count,
    const reshade::api::pipeline_subobject* subobjects) {
  bool modified = false;
  for (uint32_t index = 0; index < subobject_count; index++) {
    if (subobjects[index].type != reshade::api::pipeline_subobject_type::pixel_shader) continue;

    auto* shader = static_cast<reshade::api::shader_desc*>(subobjects[index].data);
    if (shader == nullptr || shader->code == nullptr || shader->code_size == 0u) continue;
    if (renodx::utils::hash::ComputeCRC32(static_cast<const uint8_t*>(shader->code), shader->code_size) != BLOOM_BLUR_SHADER_HASH) continue;

    if (!seen_logged.exchange(true, std::memory_order_relaxed)) {
      reshade::log::message(reshade::log::level::info, "telltale: patch constants: shader 0x2E83510E seen at creation");
    }

    // The shader desc is the device hook's local copy: a different size is fine, the hook creates the shader from what is left here
    const auto old_size = shader->code_size;
    shader->code = __bloom_blur_test_dx11.data();
    shader->code_size = __bloom_blur_test_dx11.size();
    RequestSettingsBuffer(shader->code, "bloom blur test");
    modified = true;

    if (!substituted_logged.exchange(true, std::memory_order_relaxed)) {
      reshade::log::message(
          reshade::log::level::info,
          std::format("telltale: patch constants: bytecode substituted, old size {} new size {}", old_size, shader->code_size).c_str());
    }
  }
  return modified;
}

static void OnInitPipeline(
    reshade::api::device* device,
    reshade::api::pipeline_layout layout,
    uint32_t subobject_count,
    const reshade::api::pipeline_subobject* subobjects,
    reshade::api::pipeline pipeline) {
  const void* patched_code = pending_patched_code;
  if (patched_code == nullptr) return;
  pending_patched_code = nullptr;

  for (uint32_t index = 0; index < subobject_count; index++) {
    if (subobjects[index].type != reshade::api::pipeline_subobject_type::pixel_shader) continue;
    const auto* shader = static_cast<const reshade::api::shader_desc*>(subobjects[index].data);
    if (shader == nullptr || shader->code != patched_code) continue;

    if (flagged_pipelines.emplace(pipeline.handle, pending_reason).second) {
      flagged_count.fetch_add(1, std::memory_order_relaxed);
    }
    return;
  }

  // Failed creates leave their request behind; one that does not match this pipeline is dropped here
  if (!failure_logged.exchange(true, std::memory_order_relaxed)) {
    reshade::log::message(
        reshade::log::level::warning, "telltale: patch constants: a settings buffer request matched no pixel shader at init_pipeline");
  }
}

static void OnDestroyPipeline(reshade::api::device* device, reshade::api::pipeline pipeline) {
  if (flagged_count.load(std::memory_order_relaxed) == 0u) return;
  if (flagged_pipelines.erase(pipeline.handle) != 0u) {
    flagged_count.fetch_sub(1, std::memory_order_relaxed);
  }
}

static void PushIfFlagged(reshade::api::command_list* cmd_list) {
  const char* reason = GetFlaggedReason(cmd_list);
  if (reason == nullptr) return;
  const auto pipeline = renodx::utils::state::GetBoundShaderPipeline(cmd_list, reshade::api::pipeline_stage::pixel_shader);

  auto layout = reshade::api::pipeline_layout{0u};
  int32_t layout_param = -1;
  uint32_t offset = 0u;
  renodx::utils::shader::GetPipelineShaderDetails(pipeline, [&](const auto& details) {
    layout = details.injection_layout;
    layout_param = details.injection_index;
    offset = static_cast<uint32_t>(details.injection_constant_buffer_offset);
  });

  auto* injection = renodx::mods::shader::shader_injection;
  const auto injection_size = renodx::mods::shader::shader_injection_size;
  if (layout.handle == 0u || layout_param < 0 || injection == nullptr || injection_size == 0u) {
    if (!failure_logged.exchange(true, std::memory_order_relaxed)) {
      reshade::log::message(
          reshade::log::level::warning,
          std::format(
              "telltale: patch constants: cannot push the settings buffer for flagged pipeline 0x{:X}, injection layout 0x{:X} param {} data {}",
              pipeline.handle, layout.handle, layout_param, static_cast<const void*>(injection))
              .c_str());
    }
    return;
  }

  renodx::utils::constants::PushShaderInjections(
      cmd_list,
      layout,
      static_cast<uint32_t>(layout_param),
      false,
      {injection, injection_size},
      (renodx::mods::shader::constant_buffer_offset != 0u ? renodx::mods::shader::constant_buffer_offset : offset));

  if (!first_draw_logged.exchange(true, std::memory_order_relaxed)) {
    reshade::log::message(
        reshade::log::level::info,
        std::format(
            "telltale: patch constants: first draw with the settings buffer bound, flagged pixel pipeline 0x{:X} (patched by {}), push_constants at draw time (layout 0x{:X} param {})",
            pipeline.handle, reason, layout.handle, layout_param)
            .c_str());
  }
}

static bool OnDraw(
    reshade::api::command_list* cmd_list,
    uint32_t vertex_count,
    uint32_t instance_count,
    uint32_t first_vertex,
    uint32_t first_instance) {
  PushIfFlagged(cmd_list);
  return false;
}

static bool OnDrawIndexed(
    reshade::api::command_list* cmd_list,
    uint32_t index_count,
    uint32_t instance_count,
    uint32_t first_index,
    int32_t vertex_offset,
    uint32_t first_instance) {
  PushIfFlagged(cmd_list);
  return false;
}

}  // namespace internal

inline void Use(DWORD fdw_reason, const renodx::mods::shader::CustomShaders& custom_shaders) {
  switch (fdw_reason) {
    case DLL_PROCESS_ATTACH: {
      if (CurrentTitle() == Title::UNKNOWN) break;

      int test_value = 0;
      reshade::get_config_value(nullptr, internal::CONFIG_SECTION, internal::CONFIG_KEY, test_value);
      internal::test_enabled = (test_value == 1);
      if (internal::test_enabled && custom_shaders.contains(internal::BLOOM_BLUR_SHADER_HASH)) {
        internal::test_enabled = false;
        reshade::log::message(
            reshade::log::level::info, "telltale: patch constants: test skipped, shader 0x2E83510E is registered by this title");
      }
      if (internal::test_enabled) {
        reshade::log::message(reshade::log::level::info, "telltale: patch constants: test enabled, [renodx-telltale-dev] PatchConstantsTest=1");
      } else if (test_value != 1) {
        reshade::log::message(
            reshade::log::level::info, "telltale: patch constants: test off, [renodx-telltale-dev] PatchConstantsTest is not 1 (default 0)");
      }

      reshade::register_event<reshade::addon_event::init_pipeline>(internal::OnInitPipeline);
      reshade::register_event<reshade::addon_event::destroy_pipeline>(internal::OnDestroyPipeline);
      reshade::register_event<reshade::addon_event::draw>(internal::OnDraw);
      reshade::register_event<reshade::addon_event::draw_indexed>(internal::OnDrawIndexed);
      if (internal::test_enabled) {
        renodx::utils::pipeline::RegisterOnCreateCallback(internal::OnCreatePipeline);
      }
      internal::registered = true;
      break;
    }
    case DLL_PROCESS_DETACH:
      if (!internal::registered) break;
      internal::registered = false;
      if (internal::test_enabled) {
        renodx::utils::pipeline::UnregisterOnCreateCallback(internal::OnCreatePipeline);
      }
      reshade::unregister_event<reshade::addon_event::draw_indexed>(internal::OnDrawIndexed);
      reshade::unregister_event<reshade::addon_event::draw>(internal::OnDraw);
      reshade::unregister_event<reshade::addon_event::destroy_pipeline>(internal::OnDestroyPipeline);
      reshade::unregister_event<reshade::addon_event::init_pipeline>(internal::OnInitPipeline);
      break;
  }
}

}  // namespace telltale::patch_constants
