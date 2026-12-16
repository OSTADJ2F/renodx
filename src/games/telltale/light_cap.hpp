/*
 * Copyright (C) 2024 Carlos Lopez
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include <windows.h>

#include <include/reshade.hpp>

#include <atomic>
#include <cstdint>
#include <format>
#include <vector>

#include "../../utils/hash.hpp"
#include "../../utils/pipeline.hpp"
#include "./light_cap_patch.hpp"
#include "./patch_constants.hpp"
#include "./title.hpp"
#include "./tonemap_patch.hpp"

// Lifts the game's 4.0 clamp on every lit material by rewriting the literal in the pixel shader bytecode when the game creates the
// shader (see light_cap_patch.hpp). No second shader object and no pipeline clone. Shader creation is multi-threaded (tens of
// thousands of shaders per load), so the callback takes no lock and keeps its counters atomic.
//
// Dev switch (ReShade.ini): [renodx-telltale-dev] LightCap=0 turns the patch off (default 1). Read once at attach.
//
// The same callback then hands the pixel shaders the tonemap recipes can match to tonemap_patch.hpp (after the light cap edit, on the edited
// bytecode, so both patches land), and flags their pipelines for the settings buffer (patch_constants.hpp). The callback is registered
// even with LightCap=0, the recipes need it.
//
// Call Use(fdw_reason) from DllMain after renodx::mods::shader::Use: the shader replacements hash the bytecode the game passed, and
// they must see it before this patch changes it.
namespace telltale::light_cap {

namespace internal {

constexpr const char* CONFIG_SECTION = "renodx-telltale-dev";
constexpr const char* CONFIG_KEY = "LightCap";
constexpr uint64_t IDLE_MILLISECONDS = 2000;

static bool registered = false;
static bool light_cap_enabled = true;
static std::atomic_uint32_t patched_count = 0;
static std::atomic_uint32_t seen_count = 0;
static std::atomic_uint32_t logged_patched_count = 0;
static std::atomic_uint64_t last_patch_tick = 0;
static std::atomic_bool callback_logged = false;
static std::atomic_bool first_patch_logged = false;
static std::atomic_bool in_place_logged = false;
static std::atomic_bool copy_logged = false;

// Private patched copies for bytecode in read-only memory, one per patched pixel shader of the current create call. Per thread, and reused
// by the next create call on that thread: pipeline.hpp's init_pipeline handler (OnInitPipeline, which consumes the pending original hash
// that holds this pointer, and ClonePipelineSubObjects, which deep-copies the code) runs on the same thread before the next create.
static thread_local std::vector<std::vector<uint8_t>> copies;

// The tonemap recipe's output for the current create call, same lifetime reasoning as "copies"
static thread_local std::vector<uint8_t> recipe_output;

static bool OnCreatePipeline(
    reshade::api::device* device,
    reshade::api::pipeline_layout layout,
    uint32_t subobject_count,
    const reshade::api::pipeline_subobject* subobjects) {
  if (!callback_logged.exchange(true, std::memory_order_relaxed)) {
    reshade::log::message(reshade::log::level::info, "telltale: light cap create callback fired");
  }

  if (!light_cap_enabled && !tonemap_patch::Active()) return false;

  bool modified = false;
  size_t copies_used = 0;
  for (uint32_t index = 0; index < subobject_count; index++) {
    if (subobjects[index].type != reshade::api::pipeline_subobject_type::pixel_shader) continue;

    const auto* shader = static_cast<const reshade::api::shader_desc*>(subobjects[index].data);
    if (shader == nullptr || shader->code == nullptr) continue;
    seen_count.fetch_add(1, std::memory_order_relaxed);

    auto* code = const_cast<uint8_t*>(static_cast<const uint8_t*>(shader->code));
    auto* mutable_shader = static_cast<reshade::api::shader_desc*>(subobjects[index].data);

    // The recipes are matched against the bytecode the game passed (custom shader hashes), so its hash is taken before the light cap edit
    const bool recipe_candidate = tonemap_patch::HasCandidate(code, shader->code_size);
    const uint32_t original_hash = recipe_candidate ? renodx::utils::hash::ComputeCRC32(code, shader->code_size) : 0u;

    if (light_cap_enabled && HasCapCandidate(code, shader->code_size)) {
      // Bytecode in read-only memory (a shader replacement's, or a mapped file) is patched in a private copy handed to the creation instead
      MEMORY_BASIC_INFORMATION memory = {};
      constexpr DWORD WRITABLE = PAGE_READWRITE | PAGE_WRITECOPY | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY;
      const bool writable = VirtualQuery(code, &memory, sizeof(memory)) != 0 && (memory.Protect & WRITABLE) != 0
                            && static_cast<size_t>(static_cast<const uint8_t*>(memory.BaseAddress) + memory.RegionSize - code) >= shader->code_size;
      bool lifted = false;
      if (writable) {
        if (PatchContainer(code, shader->code_size) != 0) {
          lifted = true;
          if (!in_place_logged.exchange(true, std::memory_order_relaxed)) {
            reshade::log::message(reshade::log::level::info, "telltale: light cap patches in place");
          }
        }
      } else {
        if (copies_used == copies.size()) {
          copies.emplace_back();
        }
        std::vector<uint8_t>& copy = copies[copies_used];
        copy.assign(code, code + shader->code_size);
        if (PatchContainer(copy.data(), copy.size()) != 0) {
          lifted = true;
          copies_used++;
          mutable_shader->code = copy.data();
          if (!copy_logged.exchange(true, std::memory_order_relaxed)) {
            reshade::log::message(reshade::log::level::info, "telltale: light cap patches a copy (bytecode memory is read-only)");
          }
        }
      }

      if (lifted) {
        last_patch_tick.store(GetTickCount64(), std::memory_order_relaxed);
        patched_count.fetch_add(1, std::memory_order_relaxed);
        modified = true;
        if (!first_patch_logged.exchange(true, std::memory_order_relaxed)) {
          reshade::log::message(reshade::log::level::info, "telltale: light cap patched the first pixel shader");
        }
      }
    }

    if (recipe_candidate
        && tonemap_patch::Apply(original_hash, static_cast<const uint8_t*>(mutable_shader->code), mutable_shader->code_size, &recipe_output)) {
      mutable_shader->code = recipe_output.data();
      mutable_shader->code_size = recipe_output.size();
      patch_constants::RequestSettingsBuffer(mutable_shader->code, tonemap_patch::RecipeName());
      modified = true;
    }
  }
  return modified;
}

// Logs once per burst of patches, after the shader creation settled (a level load creates tens of thousands)
static void OnPresent(
    reshade::api::command_queue* queue,
    reshade::api::swapchain* swapchain,
    const reshade::api::rect* source_rect,
    const reshade::api::rect* dest_rect,
    uint32_t dirty_rect_count,
    const reshade::api::rect* dirty_rects) {
  const uint32_t patched = patched_count.load(std::memory_order_relaxed);
  if (patched == logged_patched_count.load(std::memory_order_relaxed)) return;
  if (GetTickCount64() - last_patch_tick.load(std::memory_order_relaxed) < IDLE_MILLISECONDS) return;

  logged_patched_count.store(patched, std::memory_order_relaxed);
  reshade::log::message(
      reshade::log::level::info,
      std::format("telltale: light cap patched={} seen={}", patched, seen_count.load(std::memory_order_relaxed)).c_str());
}

}  // namespace internal

inline uint32_t PatchedCount() {
  return internal::patched_count.load(std::memory_order_relaxed);
}

inline void Use(DWORD fdw_reason) {
  switch (fdw_reason) {
    case DLL_PROCESS_ATTACH: {
      if (CurrentTitle() == Title::UNKNOWN) {
        reshade::log::message(reshade::log::level::info, "telltale: light cap inactive, unknown title");
        break;
      }

      int enabled = 1;
      const bool configured = reshade::get_config_value(nullptr, internal::CONFIG_SECTION, internal::CONFIG_KEY, enabled);
      internal::light_cap_enabled = (enabled != 0);
      if (internal::light_cap_enabled) {
        reshade::log::message(
            reshade::log::level::info,
            configured ? "telltale: light cap on, [renodx-telltale-dev] LightCap is set" : "telltale: light cap on, LightCap not set (default 1)");
      } else {
        reshade::log::message(reshade::log::level::info, "telltale: light cap off, [renodx-telltale-dev] LightCap=0");
      }
      renodx::utils::pipeline::RegisterOnCreateCallback(internal::OnCreatePipeline);
      reshade::register_event<reshade::addon_event::present>(internal::OnPresent);
      internal::registered = true;
      break;
    }
    case DLL_PROCESS_DETACH:
      if (!internal::registered) break;
      internal::registered = false;
      reshade::unregister_event<reshade::addon_event::present>(internal::OnPresent);
      renodx::utils::pipeline::UnregisterOnCreateCallback(internal::OnCreatePipeline);
      break;
  }
}

}  // namespace telltale::light_cap
