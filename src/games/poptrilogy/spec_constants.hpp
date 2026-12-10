/*
 * Copyright (C) 2026 Carlos Lopez
 * SPDX-License-Identifier: MIT
 */

#pragma once

// ReShade's vkCreateGraphicsPipelines hook never reads VkPipelineShaderStageCreateInfo::pSpecializationInfo, so any
// pipeline RenoDX rebuilds loses the game's specialization constants. This detours ReShade's own hook to remember the
// create infos of the call in flight, and a create_pipeline handler (registered before every RenoDX handler) copies
// each stage's constants into shader_desc::spec_constants so rebuilds and DevKit clones keep them.

#include <Windows.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <format>
#include <map>
#include <mutex>
#include <set>
#include <span>
#include <string>
#include <utility>

#include <include/reshade.hpp>

#include "../../utils/detour.hpp"
#include "../../utils/hash.hpp"

namespace poptrilogy::spec_constants {

// Mirrors of the Vulkan structs (x64 layout); the Vulkan headers are not part of the RenoDX tree.
struct VkSpecializationMapEntry {
  uint32_t constantID;
  uint32_t offset;
  size_t size;
};

struct VkSpecializationInfo {
  uint32_t mapEntryCount;
  const VkSpecializationMapEntry* pMapEntries;
  size_t dataSize;
  const void* pData;
};

struct VkPipelineShaderStageCreateInfo {
  int32_t sType;
  const void* pNext;
  uint32_t flags;
  uint32_t stage;
  uint64_t module;
  const char* pName;
  const VkSpecializationInfo* pSpecializationInfo;
};

struct VkGraphicsPipelineCreateInfo {
  int32_t sType;
  const void* pNext;
  uint32_t flags;
  uint32_t stageCount;
  const VkPipelineShaderStageCreateInfo* pStages;
  const void* pVertexInputState;
  const void* pInputAssemblyState;
  const void* pTessellationState;
  const void* pViewportState;
  const void* pRasterizationState;
  const void* pMultisampleState;
  const void* pDepthStencilState;
  const void* pColorBlendState;
  const void* pDynamicState;
  uint64_t layout;
  uint64_t renderPass;
  uint32_t subpass;
  uint64_t basePipelineHandle;
  int32_t basePipelineIndex;
};

static_assert(sizeof(void*) == 8, "poptrilogy::spec_constants mirrors the x64 Vulkan ABI");
static_assert(sizeof(VkSpecializationMapEntry) == 16);
static_assert(sizeof(VkSpecializationInfo) == 32);
static_assert(sizeof(VkPipelineShaderStageCreateInfo) == 48);
static_assert(sizeof(VkGraphicsPipelineCreateInfo) == 144);

namespace internal {

using CreateGraphicsPipelinesFunction = int32_t(__stdcall*)(void* device, void* pipeline_cache, uint32_t create_info_count,
                                                           const VkGraphicsPipelineCreateInfo* create_infos,
                                                           const void* allocator, void* pipelines);
using GetDeviceProcAddrFunction = void*(__stdcall*)(void* device, const char* name);

// create_pipeline fires once per create info, in order, only when no custom allocator is passed.
struct CallState {
  const VkGraphicsPipelineCreateInfo* create_infos = nullptr;
  uint32_t create_info_count = 0;
  uint32_t next_index = 0;
};

constexpr std::array LOGGED_SHADER_HASHES = {0x9C2679E4u, 0xE228E2B8u};
constexpr size_t MAX_LOGGED_SETS_PER_SHADER = 25;

inline thread_local CallState* current_call = nullptr;
inline CreateGraphicsPipelinesFunction original_create_graphics_pipelines = nullptr;
inline std::atomic_bool install_attempted = false;
inline bool installed = false;
inline std::mutex log_mutex;
inline std::map<uint32_t, std::set<std::string>> logged_sets;

inline int32_t __stdcall HookedCreateGraphicsPipelines(void* device, void* pipeline_cache, uint32_t create_info_count,
                                                      const VkGraphicsPipelineCreateInfo* create_infos,
                                                      const void* allocator, void* pipelines) {
  CallState state = {
      .create_infos = (allocator == nullptr ? create_infos : nullptr),
      .create_info_count = create_info_count,
  };
  CallState* previous_call = std::exchange(current_call, &state);
  const int32_t result = original_create_graphics_pipelines(device, pipeline_cache, create_info_count, create_infos, allocator, pipelines);
  current_call = previous_call;
  return result;
}

inline bool OnCreatePipeline(reshade::api::device* device, reshade::api::pipeline_layout layout, uint32_t subobject_count,
                             const reshade::api::pipeline_subobject* subobjects) {
  CallState* call = current_call;
  if (call == nullptr || call->create_infos == nullptr) return false;

  static std::atomic_bool logged_overrun = false;
  if (call->next_index >= call->create_info_count) {
    if (!logged_overrun.exchange(true)) {
      reshade::log::message(reshade::log::level::warning, "poptrilogy: spec constants: create_pipeline fired more times than create infos, skipping");
    }
    return false;
  }
  // The index advances for every event of this call, whether or not the pipeline has specialization constants.
  const VkGraphicsPipelineCreateInfo& create_info = call->create_infos[call->next_index++];

  for (uint32_t i = 0; i < subobject_count; ++i) {
    uint32_t stage_flag = 0;
    switch (subobjects[i].type) {
      case reshade::api::pipeline_subobject_type::vertex_shader:
        stage_flag = 0x1;
        break;
      case reshade::api::pipeline_subobject_type::hull_shader:
        stage_flag = 0x2;
        break;
      case reshade::api::pipeline_subobject_type::domain_shader:
        stage_flag = 0x4;
        break;
      case reshade::api::pipeline_subobject_type::geometry_shader:
        stage_flag = 0x8;
        break;
      case reshade::api::pipeline_subobject_type::pixel_shader:
        stage_flag = 0x10;
        break;
      case reshade::api::pipeline_subobject_type::amplification_shader:
        stage_flag = 0x40;
        break;
      case reshade::api::pipeline_subobject_type::mesh_shader:
        stage_flag = 0x80;
        break;
      default:
        continue;
    }

    auto* desc = static_cast<reshade::api::shader_desc*>(subobjects[i].data);
    if (desc == nullptr || desc->code_size == 0 || desc->spec_constants != 0) continue;

    const auto stages = std::span(create_info.pStages, create_info.stageCount);
    const auto stage_it = std::ranges::find(stages, stage_flag, &VkPipelineShaderStageCreateInfo::stage);
    if (stage_it == stages.end()) continue;

    const VkSpecializationInfo* specialization = stage_it->pSpecializationInfo;
    if (specialization == nullptr || specialization->mapEntryCount == 0) continue;

    static std::atomic_bool logged_mismatch = false;
    // Compare text, not pointers: RenoDX replacement rewrites entry_point to its own "main" literal.
    if (desc->entry_point != nullptr && stage_it->pName != nullptr
        && std::string_view(desc->entry_point) != std::string_view(stage_it->pName)) {
      if (!logged_mismatch.exchange(true)) {
        reshade::log::message(reshade::log::level::warning, "poptrilogy: spec constants: shader entry point does not match the create info stage, skipping (create_pipeline event order assumption failed)");
      }
      continue;
    }

    // Never freed: DevKit pipeline clones copy shader_desc and keep pointing at these arrays.
    auto* ids = new uint32_t[specialization->mapEntryCount];
    auto* values = new uint32_t[specialization->mapEntryCount];
    uint32_t count = 0;
    for (uint32_t e = 0; e < specialization->mapEntryCount; ++e) {
      const VkSpecializationMapEntry& entry = specialization->pMapEntries[e];
      if (entry.size != sizeof(uint32_t) || entry.offset + sizeof(uint32_t) > specialization->dataSize) continue;
      ids[count] = entry.constantID;
      std::memcpy(&values[count], static_cast<const uint8_t*>(specialization->pData) + entry.offset, sizeof(uint32_t));
      ++count;
    }
    if (count == 0) continue;

    desc->spec_constants = count;
    desc->spec_constant_ids = ids;
    desc->spec_constant_values = values;

    const uint32_t shader_hash = renodx::utils::hash::ComputeCRC32(static_cast<const uint8_t*>(desc->code), desc->code_size);
    if (std::ranges::find(LOGGED_SHADER_HASHES, shader_hash) == LOGGED_SHADER_HASHES.end()) continue;

    std::string set_description;
    for (uint32_t c = 0; c < count; ++c) {
      set_description += std::format("{}{}={:#x}", (c == 0 ? "" : ", "), ids[c], values[c]);
    }
    const std::scoped_lock lock(log_mutex);
    auto& sets = logged_sets[shader_hash];
    if (sets.size() < MAX_LOGGED_SETS_PER_SHADER && sets.insert(set_description).second) {
      reshade::log::message(
          reshade::log::level::info,
          std::format("poptrilogy: spec constants captured for shader {:#010X} (stage {:#x}): id=value {}", shader_hash, stage_flag, set_description).c_str());
    }
  }
  return false;
}

inline void OnInitDevice(reshade::api::device* device) {
  if (device->get_api() != reshade::api::device_api::vulkan) return;
  if (install_attempted.exchange(true)) return;

  const HMODULE reshade_module = reshade::internal::get_reshade_module_handle();
  const auto get_device_proc_addr = reinterpret_cast<GetDeviceProcAddrFunction>(
      reshade_module == nullptr ? nullptr : GetProcAddress(reshade_module, "vkGetDeviceProcAddr"));
  if (get_device_proc_addr == nullptr) {
    reshade::log::message(reshade::log::level::warning, "poptrilogy: spec constants: ReShade vkGetDeviceProcAddr export not found, hook not installed");
    return;
  }

  void* target = get_device_proc_addr(reinterpret_cast<void*>(device->get_native()), "vkCreateGraphicsPipelines");
  if (target == nullptr) {
    reshade::log::message(reshade::log::level::warning, "poptrilogy: spec constants: ReShade vkCreateGraphicsPipelines not found, hook not installed");
    return;
  }

  original_create_graphics_pipelines = reinterpret_cast<CreateGraphicsPipelinesFunction>(target);
  try {
    renodx::utils::detour::Install(std::array{renodx::utils::detour::Function(
        reinterpret_cast<void**>(&original_create_graphics_pipelines), reinterpret_cast<void*>(&HookedCreateGraphicsPipelines))});
    installed = true;
    reshade::log::message(reshade::log::level::info, std::format("poptrilogy: spec constants: vkCreateGraphicsPipelines detour installed at {:p}", target).c_str());
  } catch (const std::exception& error) {
    reshade::log::message(reshade::log::level::error, std::format("poptrilogy: spec constants: detour failed: {}", error.what()).c_str());
  }
}

}  // namespace internal

// Call before any RenoDX Use(): ReShade stops a bool event at the first handler that returns true, so this handler
// (which always returns false) must be registered first to see every pipeline.
inline void Register() {
  reshade::register_event<reshade::addon_event::init_device>(internal::OnInitDevice);
  reshade::register_event<reshade::addon_event::create_pipeline>(internal::OnCreatePipeline);
}

inline void Unregister() {
  reshade::unregister_event<reshade::addon_event::create_pipeline>(internal::OnCreatePipeline);
  reshade::unregister_event<reshade::addon_event::init_device>(internal::OnInitDevice);
  if (!internal::installed) return;
  try {
    renodx::utils::detour::Uninstall(std::array{renodx::utils::detour::Function(
        reinterpret_cast<void**>(&internal::original_create_graphics_pipelines), reinterpret_cast<void*>(&internal::HookedCreateGraphicsPipelines))});
  } catch (const std::exception&) {
  }
  internal::installed = false;
}

}  // namespace poptrilogy::spec_constants
