/*
 * Copyright (C) 2026 Carlos Lopez
 * SPDX-License-Identifier: MIT
 */

#pragma once

// OpenJade loads AMD's FidelityFX API DLL (amd_fidelityfx_vk.dll, FSR 3.1 "ffx api") lazily when FSR is enabled. This
// detours LoadLibrary* to catch that load, then detours the DLL's five exports. While *upscaler_mode >= 1 the FSR
// upscale dispatch is replaced by a DLSS evaluation (poptrilogy::ngx); any failure falls back to the original FSR
// dispatch. Create/query/configure/destroy always pass through, so the game keeps FSR's jitter and ratio queries.
//
// The FidelityFX API structs below are minimal mirrors (x64 layout) of the MIT-licensed FidelityFX SDK headers
// ffx_api.h / ffx_api_types.h / ffx_upscale.h / vk/ffx_api_vk.h. Copyright (C) Advanced Micro Devices, Inc., MIT.

#include <Windows.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <format>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <utility>

#include <include/reshade.hpp>

#include "../../utils/detour.hpp"
#include "../../utils/resource.hpp"
#include "./vk_ngx.hpp"

namespace poptrilogy::ffx_dlss {

// ---- FidelityFX API mirrors ----

constexpr uint32_t FFX_RETURN_OK = 0;
constexpr uint64_t FFX_CREATE_DESC_TYPE_BACKEND_VK_DEPRECATED = 0x0000003u;
constexpr uint64_t FFX_CREATE_DESC_TYPE_BACKEND_VK = 0x01000003u;
constexpr uint64_t FFX_CREATE_DESC_TYPE_UPSCALE = 0x00010000u;
constexpr uint64_t FFX_DISPATCH_DESC_TYPE_UPSCALE = 0x00010001u;

constexpr uint32_t FFX_UPSCALE_ENABLE_DISPLAY_RESOLUTION_MOTION_VECTORS = 1u << 1;
constexpr uint32_t FFX_UPSCALE_ENABLE_MOTION_VECTORS_JITTER_CANCELLATION = 1u << 2;
constexpr uint32_t FFX_UPSCALE_ENABLE_DEPTH_INVERTED = 1u << 3;
constexpr uint32_t FFX_UPSCALE_ENABLE_AUTO_EXPOSURE = 1u << 5;

struct FfxHeader {
  uint64_t type;
  FfxHeader* pNext;
};

struct FfxDimensions2D {
  uint32_t width;
  uint32_t height;
};

struct FfxFloatCoords2D {
  float x;
  float y;
};

struct FfxResourceDescription {
  uint32_t type;
  uint32_t format;
  uint32_t width;
  uint32_t height;
  uint32_t depth;
  uint32_t mip_count;
  uint32_t flags;
  uint32_t usage;
};

struct FfxResource {
  void* resource;  // VkImage
  FfxResourceDescription description;
  uint32_t state;
};

// Shared prefix of ffxCreateBackendVKDesc (deviceContext.vkDevice) and the deprecated ffxCreateBackendVKDesc_DEPRECATED.
struct FfxCreateBackendVkDesc {
  FfxHeader header;
  uint64_t vk_device;
};

struct FfxCreateContextDescUpscale {
  FfxHeader header;
  uint32_t flags;
  FfxDimensions2D max_render_size;
  FfxDimensions2D max_upscale_size;
  void* fp_message;
};

// Only the prefix up to `reset` is read; the SDK 1.1 tail (camera fields, flags) is not needed.
struct FfxDispatchDescUpscale {
  FfxHeader header;
  void* command_list;  // VkCommandBuffer
  FfxResource color;
  FfxResource depth;
  FfxResource motion_vectors;
  FfxResource exposure;
  FfxResource reactive;
  FfxResource transparency_and_composition;
  FfxResource output;
  FfxFloatCoords2D jitter_offset;
  FfxFloatCoords2D motion_vector_scale;
  FfxDimensions2D render_size;
  FfxDimensions2D upscale_size;
  bool enable_sharpening;
  float sharpness;
  float frame_time_delta;
  float pre_exposure;
  bool reset;
};

static_assert(sizeof(void*) == 8, "poptrilogy::ffx_dlss mirrors the x64 FidelityFX ABI");
static_assert(sizeof(FfxResourceDescription) == 32);
static_assert(sizeof(FfxResource) == 48);
static_assert(offsetof(FfxCreateContextDescUpscale, max_render_size) == 20);
static_assert(offsetof(FfxDispatchDescUpscale, color) == 24);
static_assert(offsetof(FfxDispatchDescUpscale, output) == 24 + (6 * 48));
static_assert(offsetof(FfxDispatchDescUpscale, jitter_offset) == 24 + (7 * 48));

namespace internal {

using LoadLibraryWFunction = HMODULE(WINAPI*)(LPCWSTR);
using LoadLibraryAFunction = HMODULE(WINAPI*)(LPCSTR);
using LoadLibraryExWFunction = HMODULE(WINAPI*)(LPCWSTR, HANDLE, DWORD);
using LoadLibraryExAFunction = HMODULE(WINAPI*)(LPCSTR, HANDLE, DWORD);

using CreateContextFunction = uint32_t(__cdecl*)(void** context, FfxHeader* desc, const void* memory_callbacks);
using DestroyContextFunction = uint32_t(__cdecl*)(void** context, const void* memory_callbacks);
using ConfigureFunction = uint32_t(__cdecl*)(void** context, const FfxHeader* desc);
using QueryFunction = uint32_t(__cdecl*)(void** context, FfxHeader* desc);
using DispatchFunction = uint32_t(__cdecl*)(void** context, const FfxHeader* desc);

struct ContextInfo {
  uint32_t flags = 0;
  FfxDimensions2D max_render_size = {};
  FfxDimensions2D max_upscale_size = {};
  uint64_t vk_device = 0;
};

enum class ViewKind : uint8_t { SHADER_RESOURCE, UNORDERED_ACCESS };

struct ViewKey {
  uint64_t image;
  uint32_t format;
  ViewKind kind;
  auto operator<=>(const ViewKey&) const = default;
};

// One input resolved to the image DLSS should read: the RenoDX clone when it is active, else the game's own image.
struct ResolvedImage {
  reshade::api::resource resource = {0u};
  reshade::api::format format = reshade::api::format::unknown;
  uint32_t width = 0;
  uint32_t height = 0;
  bool cloned = false;
};

inline float* upscaler_mode = nullptr;
inline std::atomic_bool install_attempted = false;
inline std::atomic_bool ffx_hooked = false;
inline std::mutex state_mutex;
inline std::map<void*, ContextInfo> contexts;
inline std::map<uint64_t, reshade::api::device*> devices;  // native VkDevice -> ReShade device
inline std::map<ViewKey, reshade::api::resource_view> views;
inline std::set<std::string> logged_reasons;

inline LoadLibraryWFunction original_load_library_w = &LoadLibraryW;
inline LoadLibraryAFunction original_load_library_a = &LoadLibraryA;
inline LoadLibraryExWFunction original_load_library_ex_w = &LoadLibraryExW;
inline LoadLibraryExAFunction original_load_library_ex_a = &LoadLibraryExA;

inline CreateContextFunction original_create_context = nullptr;
inline DestroyContextFunction original_destroy_context = nullptr;
inline ConfigureFunction original_configure = nullptr;
inline QueryFunction original_query = nullptr;
inline DispatchFunction original_dispatch = nullptr;

inline void Log(const reshade::log::level level, const std::string& message) {
  reshade::log::message(level, std::format("poptrilogy: ffx dlss: {}", message).c_str());
}

// Logs each distinct reason once so a failing dispatch cannot flood the log.
inline void LogOnce(const reshade::log::level level, const std::string& message) {
  {
    const std::scoped_lock lock(state_mutex);
    if (!logged_reasons.insert(message).second) return;
  }
  Log(level, message);
}

// Mirrors of the Vulkan formats the game's upscaler inputs can have; 0 (VK_FORMAT_UNDEFINED) means unmapped.
inline uint32_t ToVkFormat(const reshade::api::format format) {
  using reshade::api::format;
  switch (format) {
    case format::r8_unorm:
      return 9;
    case format::r8g8_unorm:
      return 16;
    case format::r8g8b8a8_unorm:
      return 37;
    case format::r8g8b8a8_unorm_srgb:
      return 43;
    case format::b8g8r8a8_unorm:
      return 44;
    case format::b8g8r8a8_unorm_srgb:
      return 50;
    case format::r10g10b10a2_unorm:
      return 64;
    case format::r16_unorm:
      return 70;
    case format::r16_snorm:
      return 71;
    case format::r16_float:
      return 76;
    case format::r16g16_unorm:
      return 77;
    case format::r16g16_snorm:
      return 78;
    case format::r16g16_float:
      return 83;
    case format::r16g16b16a16_unorm:
      return 91;
    case format::r16g16b16a16_snorm:
      return 92;
    case format::r16g16b16a16_float:
      return 97;
    case format::r32_float:
      return 100;
    case format::r32g32_float:
      return 103;
    case format::r32g32b32a32_float:
      return 109;
    case format::r11g11b10_float:
      return 122;
    case format::d16_unorm:
      return 124;
    case format::d32_float:
      return 126;
    case format::d24_unorm_s8_uint:
      return 129;
    case format::d32_float_s8_uint:
      return 130;
    default:
      return 0;
  }
}

// NGX perf-quality enum: 0 MaxPerf, 1 Balanced, 2 MaxQuality, 3 UltraPerformance, 4 UltraQuality, 5 DLAA.
inline int QualityFromRatio(const float ratio) {
  if (ratio < 1.05f) return 5;
  if (ratio < 1.6f) return 2;
  if (ratio < 1.85f) return 1;
  if (ratio < 2.5f) return 0;
  return 3;
}

// Returns false only on a failure; an absent resource (null image) resolves to an empty ResolvedImage.
inline bool Resolve(reshade::api::device* device, const FfxResource& input, ResolvedImage* out) {
  *out = {};
  if (input.resource == nullptr) return true;

  reshade::api::resource resolved = {reinterpret_cast<uint64_t>(input.resource)};
  bool cloned = false;
  renodx::utils::resource::GetResourceInfo(resolved, [&resolved, &cloned](const renodx::utils::resource::ResourceInfo& info) {
    if (!info.clone_enabled || info.clone.handle == 0u) return;
    resolved = info.clone;
    cloned = true;
  });

  const reshade::api::resource_desc desc = device->get_resource_desc(resolved);
  if (desc.type != reshade::api::resource_type::texture_2d) return false;

  *out = {
      .resource = resolved,
      .format = desc.texture.format,
      .width = desc.texture.width,
      .height = desc.texture.height,
      .cloned = cloned,
  };
  return true;
}

// Views are cached per (image, format, kind) and dropped when the image or device dies.
inline bool ToDlssImage(reshade::api::device* device, const ResolvedImage& image, const ViewKind kind, ngx::DlssImage* out) {
  *out = {};
  if (image.resource.handle == 0u) return true;

  const uint32_t vk_format = ToVkFormat(image.format);
  if (vk_format == 0) return false;

  const ViewKey key = {.image = image.resource.handle, .format = vk_format, .kind = kind};
  reshade::api::resource_view view = {0u};
  {
    const std::scoped_lock lock(state_mutex);
    if (const auto it = views.find(key); it != views.end()) {
      view = it->second;
    }
  }

  if (view.handle == 0u) {
    const auto usage = (kind == ViewKind::UNORDERED_ACCESS ? reshade::api::resource_usage::unordered_access : reshade::api::resource_usage::shader_resource);
    if (!device->create_resource_view(image.resource, usage, reshade::api::resource_view_desc(image.format), &view)) return false;

    const std::scoped_lock lock(state_mutex);
    views[key] = view;
  }

  *out = {
      .image = image.resource.handle,
      .view = view.handle,
      .format = vk_format,
      .width = image.width,
      .height = image.height,
  };
  return true;
}

inline void OnInitDevice(reshade::api::device* device) {
  if (device->get_api() != reshade::api::device_api::vulkan) return;
  const std::scoped_lock lock(state_mutex);
  devices[device->get_native()] = device;
}

inline void OnDestroyDevice(reshade::api::device* device) {
  if (device->get_api() != reshade::api::device_api::vulkan) return;
  const std::scoped_lock lock(state_mutex);
  devices.erase(device->get_native());
  for (const auto& [key, view] : views) {
    device->destroy_resource_view(view);
  }
  views.clear();
}

inline void OnDestroyResource(reshade::api::device* device, reshade::api::resource resource) {
  const std::scoped_lock lock(state_mutex);
  for (auto it = views.begin(); it != views.end();) {
    if (it->first.image == resource.handle) {
      device->destroy_resource_view(it->second);
      it = views.erase(it);
    } else {
      ++it;
    }
  }
}

inline uint32_t __cdecl HookedCreateContext(void** context, FfxHeader* desc, const void* memory_callbacks) {
  const uint32_t result = original_create_context(context, desc, memory_callbacks);
  if (result != FFX_RETURN_OK || context == nullptr || *context == nullptr) return result;

  ContextInfo info = {};
  bool is_upscale = false;
  for (const FfxHeader* node = desc; node != nullptr; node = node->pNext) {
    switch (node->type) {
      case FFX_CREATE_DESC_TYPE_UPSCALE: {
        const auto* upscale = reinterpret_cast<const FfxCreateContextDescUpscale*>(node);
        info.flags = upscale->flags;
        info.max_render_size = upscale->max_render_size;
        info.max_upscale_size = upscale->max_upscale_size;
        is_upscale = true;
        break;
      }
      case FFX_CREATE_DESC_TYPE_BACKEND_VK:
      case FFX_CREATE_DESC_TYPE_BACKEND_VK_DEPRECATED:
        info.vk_device = reinterpret_cast<const FfxCreateBackendVkDesc*>(node)->vk_device;
        break;
      default:
        break;
    }
  }
  if (!is_upscale) return result;

  {
    const std::scoped_lock lock(state_mutex);
    contexts[*context] = info;
  }
  Log(reshade::log::level::info,
      std::format("upscale context created: render {}x{}, output {}x{}, flags {:#x} (inverted depth {}, display-res MVs {}, jitter-cancelled MVs {}, auto exposure {}), VkDevice {:#x}",
                  info.max_render_size.width, info.max_render_size.height, info.max_upscale_size.width, info.max_upscale_size.height, info.flags,
                  (info.flags & FFX_UPSCALE_ENABLE_DEPTH_INVERTED) != 0, (info.flags & FFX_UPSCALE_ENABLE_DISPLAY_RESOLUTION_MOTION_VECTORS) != 0,
                  (info.flags & FFX_UPSCALE_ENABLE_MOTION_VECTORS_JITTER_CANCELLATION) != 0, (info.flags & FFX_UPSCALE_ENABLE_AUTO_EXPOSURE) != 0,
                  info.vk_device));
  return result;
}

inline uint32_t __cdecl HookedDestroyContext(void** context, const void* memory_callbacks) {
  if (context != nullptr && *context != nullptr) {
    const std::scoped_lock lock(state_mutex);
    contexts.erase(*context);
  }
  return original_destroy_context(context, memory_callbacks);
}

inline uint32_t __cdecl HookedConfigure(void** context, const FfxHeader* desc) {
  return original_configure(context, desc);
}

inline uint32_t __cdecl HookedQuery(void** context, FfxHeader* desc) {
  return original_query(context, desc);
}

// True when DLSS evaluated the dispatch; false asks the caller to run FSR instead.
inline bool TryDlssDispatch(void* context, const FfxDispatchDescUpscale& dispatch) {
  ContextInfo info;
  reshade::api::device* device = nullptr;
  {
    const std::scoped_lock lock(state_mutex);
    if (const auto context_it = contexts.find(context); context_it != contexts.end()) {
      info = context_it->second;
    }
    if (const auto device_it = devices.find(info.vk_device); device_it != devices.end()) {
      device = device_it->second;
    }
  }
  if (info.vk_device == 0u) {
    LogOnce(reshade::log::level::warning, "fallback to FSR: dispatch on an unknown context (no upscale create seen)");
    return false;
  }
  if (device == nullptr) {
    LogOnce(reshade::log::level::warning, "fallback to FSR: no ReShade device for the context's VkDevice");
    return false;
  }
  if (!ngx::IsReady(info.vk_device)) {
    LogOnce(reshade::log::level::warning, "fallback to FSR: NGX is not ready for this VkDevice");
    return false;
  }
  if (dispatch.command_list == nullptr) {
    LogOnce(reshade::log::level::warning, "fallback to FSR: dispatch has no command buffer");
    return false;
  }

  struct Input {
    const char* name;
    const FfxResource* source;
    ViewKind kind;
    bool required;
    ResolvedImage resolved;
    ngx::DlssImage image;
  };
  Input inputs[] = {
      {"color", &dispatch.color, ViewKind::SHADER_RESOURCE, true, {}, {}},
      {"depth", &dispatch.depth, ViewKind::SHADER_RESOURCE, true, {}, {}},
      {"motion", &dispatch.motion_vectors, ViewKind::SHADER_RESOURCE, true, {}, {}},
      {"output", &dispatch.output, ViewKind::UNORDERED_ACCESS, true, {}, {}},
      {"exposure", &dispatch.exposure, ViewKind::SHADER_RESOURCE, false, {}, {}},
  };
  for (Input& input : inputs) {
    if (!Resolve(device, *input.source, &input.resolved)) {
      LogOnce(reshade::log::level::warning, std::format("fallback to FSR: {} is not a 2D texture", input.name));
      return false;
    }
    if (input.required && input.resolved.resource.handle == 0u) {
      LogOnce(reshade::log::level::warning, std::format("fallback to FSR: {} resource is missing", input.name));
      return false;
    }
    if (!ToDlssImage(device, input.resolved, input.kind, &input.image)) {
      LogOnce(reshade::log::level::warning,
              std::format("fallback to FSR: could not build a view for {} (reshade format {}, vk format {})", input.name,
                          static_cast<uint32_t>(input.resolved.format), ToVkFormat(input.resolved.format)));
      return false;
    }
  }

  static std::atomic_bool logged_first = false;
  if (!logged_first.exchange(true)) {
    std::string message = std::format("first DLSS dispatch: render {}x{}, output {}x{}, jitter ({}, {}), mv scale ({}, {}), pre-exposure {}", dispatch.render_size.width,
                                      dispatch.render_size.height, dispatch.upscale_size.width, dispatch.upscale_size.height, dispatch.jitter_offset.x,
                                      dispatch.jitter_offset.y, dispatch.motion_vector_scale.x, dispatch.motion_vector_scale.y, dispatch.pre_exposure);
    for (const Input& input : inputs) {
      message += std::format("; {}: {}", input.name,
                             (input.resolved.resource.handle == 0u)
                                 ? std::string("absent")
                                 : std::format("{}x{} reshade format {} vk format {} clone {}", input.resolved.width, input.resolved.height,
                                               static_cast<uint32_t>(input.resolved.format), input.image.format, (input.resolved.cloned ? "yes" : "no")));
    }
    Log(reshade::log::level::info, message);
  }

  const uint32_t render_width = (dispatch.render_size.width != 0 ? dispatch.render_size.width : info.max_render_size.width);
  const uint32_t render_height = (dispatch.render_size.height != 0 ? dispatch.render_size.height : info.max_render_size.height);
  const uint32_t output_width = (dispatch.upscale_size.width != 0 ? dispatch.upscale_size.width : info.max_upscale_size.width);
  const uint32_t output_height = (dispatch.upscale_size.height != 0 ? dispatch.upscale_size.height : info.max_upscale_size.height);
  if (render_width == 0 || render_height == 0 || output_width == 0 || output_height == 0) {
    LogOnce(reshade::log::level::warning, "fallback to FSR: zero render or output size");
    return false;
  }

  const ngx::DlssCreateInfo create_info = {
      .render_width = render_width,
      .render_height = render_height,
      .output_width = output_width,
      .output_height = output_height,
      .hdr = true,
      .depth_inverted = (info.flags & FFX_UPSCALE_ENABLE_DEPTH_INVERTED) != 0,
      .mv_low_res = (info.flags & FFX_UPSCALE_ENABLE_DISPLAY_RESOLUTION_MOTION_VECTORS) == 0,
      // FSR's flag says the jitter was already removed from the vectors, so the vectors are jittered when it is absent.
      .mv_jittered = (info.flags & FFX_UPSCALE_ENABLE_MOTION_VECTORS_JITTER_CANCELLATION) == 0,
      .auto_exposure = (info.flags & FFX_UPSCALE_ENABLE_AUTO_EXPOSURE) != 0 || inputs[4].image.image == 0u,
      .quality = QualityFromRatio(static_cast<float>(output_width) / static_cast<float>(render_width)),
  };
  const uint64_t command_buffer = reinterpret_cast<uint64_t>(dispatch.command_list);
  if (!ngx::CreateOrUpdateDlss(command_buffer, create_info)) {
    LogOnce(reshade::log::level::warning, "fallback to FSR: ngx::CreateOrUpdateDlss failed");
    return false;
  }

  const ngx::DlssEvalInfo eval_info = {
      .color = inputs[0].image,
      .depth = inputs[1].image,
      .motion = inputs[2].image,
      .output = inputs[3].image,
      .exposure = inputs[4].image,
      .jitter_x = dispatch.jitter_offset.x,
      .jitter_y = dispatch.jitter_offset.y,
      .mv_scale_x = dispatch.motion_vector_scale.x,
      .mv_scale_y = dispatch.motion_vector_scale.y,
      .pre_exposure = dispatch.pre_exposure,
      .render_width = render_width,
      .render_height = render_height,
      .reset = dispatch.reset,
  };
  if (!ngx::EvaluateDlss(command_buffer, eval_info)) {
    LogOnce(reshade::log::level::warning, "fallback to FSR: ngx::EvaluateDlss failed");
    return false;
  }
  return true;
}

inline uint32_t __cdecl HookedDispatch(void** context, const FfxHeader* desc) {
  if (desc != nullptr && desc->type == FFX_DISPATCH_DESC_TYPE_UPSCALE && context != nullptr && *context != nullptr && upscaler_mode != nullptr &&
      *upscaler_mode >= 1.0f && TryDlssDispatch(*context, *reinterpret_cast<const FfxDispatchDescUpscale*>(desc))) {
    return FFX_RETURN_OK;
  }
  return original_dispatch(context, desc);
}

// Detours the five exports once amd_fidelityfx_vk.dll is mapped. Runs after the real LoadLibrary returned, so the
// loader lock is released unless the game itself loaded the DLL from a DllMain.
inline void HookFfxExports() {
  if (ffx_hooked.load()) return;
  const HMODULE module = GetModuleHandleW(L"amd_fidelityfx_vk.dll");
  if (module == nullptr || ffx_hooked.exchange(true)) return;

  try {
    const std::array exports = {
        renodx::utils::detour::Export("ffxCreateContext", reinterpret_cast<void**>(&original_create_context), reinterpret_cast<void*>(&HookedCreateContext)),
        renodx::utils::detour::Export("ffxDestroyContext", reinterpret_cast<void**>(&original_destroy_context), reinterpret_cast<void*>(&HookedDestroyContext)),
        renodx::utils::detour::Export("ffxConfigure", reinterpret_cast<void**>(&original_configure), reinterpret_cast<void*>(&HookedConfigure)),
        renodx::utils::detour::Export("ffxQuery", reinterpret_cast<void**>(&original_query), reinterpret_cast<void*>(&HookedQuery)),
        renodx::utils::detour::Export("ffxDispatch", reinterpret_cast<void**>(&original_dispatch), reinterpret_cast<void*>(&HookedDispatch)),
    };
    const renodx::utils::detour::ExportInstallResult result = renodx::utils::detour::Install(module, exports);
    if (result.Complete()) {
      Log(reshade::log::level::info, std::format("FFX DLL hooked ({:p}): {} exports detoured", static_cast<void*>(module), result.installed));
    } else {
      Log(reshade::log::level::error, std::format("FFX DLL hooking incomplete: {} requested, {} installed, {} missing, {} failed", result.requested,
                                                 result.installed, result.missing, result.failed));
    }
  } catch (const std::exception& error) {
    Log(reshade::log::level::error, std::format("FFX DLL hooking threw: {}", error.what()));
  }
}

inline HMODULE WINAPI HookedLoadLibraryW(LPCWSTR name) {
  const HMODULE module = original_load_library_w(name);
  if (module != nullptr) HookFfxExports();
  return module;
}

inline HMODULE WINAPI HookedLoadLibraryA(LPCSTR name) {
  const HMODULE module = original_load_library_a(name);
  if (module != nullptr) HookFfxExports();
  return module;
}

inline HMODULE WINAPI HookedLoadLibraryExW(LPCWSTR name, HANDLE file, DWORD flags) {
  const HMODULE module = original_load_library_ex_w(name, file, flags);
  if (module != nullptr) HookFfxExports();
  return module;
}

inline HMODULE WINAPI HookedLoadLibraryExA(LPCSTR name, HANDLE file, DWORD flags) {
  const HMODULE module = original_load_library_ex_a(name, file, flags);
  if (module != nullptr) HookFfxExports();
  return module;
}

}  // namespace internal

// Call once during addon init. `upscaler_mode` must outlive the addon; a value >= 1 requests DLSS.
inline void Install(float* upscaler_mode) {
  if (internal::install_attempted.exchange(true)) return;
  internal::upscaler_mode = upscaler_mode;

  reshade::register_event<reshade::addon_event::init_device>(internal::OnInitDevice);
  reshade::register_event<reshade::addon_event::destroy_device>(internal::OnDestroyDevice);
  reshade::register_event<reshade::addon_event::destroy_resource>(internal::OnDestroyResource);

  try {
    renodx::utils::detour::Install(std::array{
        renodx::utils::detour::Function(reinterpret_cast<void**>(&internal::original_load_library_w), reinterpret_cast<void*>(&internal::HookedLoadLibraryW)),
        renodx::utils::detour::Function(reinterpret_cast<void**>(&internal::original_load_library_a), reinterpret_cast<void*>(&internal::HookedLoadLibraryA)),
        renodx::utils::detour::Function(reinterpret_cast<void**>(&internal::original_load_library_ex_w), reinterpret_cast<void*>(&internal::HookedLoadLibraryExW)),
        renodx::utils::detour::Function(reinterpret_cast<void**>(&internal::original_load_library_ex_a), reinterpret_cast<void*>(&internal::HookedLoadLibraryExA)),
    });
  } catch (const std::exception& error) {
    internal::Log(reshade::log::level::error, std::format("LoadLibrary detours failed: {}", error.what()));
  }

  // The game may have loaded the DLL before the addon initialized.
  internal::HookFfxExports();
}

}  // namespace poptrilogy::ffx_dlss
