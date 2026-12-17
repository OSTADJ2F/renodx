/*
 * Copyright (C) 2026 Carlos Lopez
 * SPDX-License-Identifier: MIT
 */

#pragma once

// Game-local NGX (DLSS Super Resolution) runtime for the Vulkan device the game creates. ReShade loads add-ons during
// vkCreateInstance, before vkCreateDevice, so this detours the loader's exports to (1) capture the VkInstance, and
// (2) append the device extensions NGX needs to the game's vkCreateDevice. NGX itself is loaded from the driver's
// _nvngx.dll (no import library); nvngx_dlss.dll is expected next to the game executable.
// The Vulkan headers are not part of the RenoDX tree, so the few Vulkan/NGX-Vulkan layouts used are mirrored below.

#include <Windows.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <format>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

#include <include/reshade.hpp>

#include <nvsdk_ngx_defs.h>
#include <nvsdk_ngx_params.h>

#include "../../utils/detour.hpp"

namespace poptrilogy::ngx {

struct DlssCreateInfo {
  uint32_t render_width, render_height, output_width, output_height;
  bool hdr, depth_inverted, mv_low_res, mv_jittered, auto_exposure;
  int quality;

  bool operator==(const DlssCreateInfo&) const = default;
};

// image is a VkImage, view a VkImageView, format a VkFormat; image == 0 means absent.
struct DlssImage {
  uint64_t image;
  uint64_t view;
  uint32_t format;
  uint32_t width, height;
};

struct DlssEvalInfo {
  DlssImage color, depth, motion, output, exposure;
  float jitter_x, jitter_y, mv_scale_x, mv_scale_y, pre_exposure;
  uint32_t render_width, render_height;
  bool reset;
};

namespace internal {

// Mirrors of the Vulkan structs (x64 layout).
struct VkDeviceCreateInfo {
  int32_t sType;
  const void* pNext;
  uint32_t flags;
  uint32_t queueCreateInfoCount;
  const void* pQueueCreateInfos;
  uint32_t enabledLayerCount;
  const char* const* ppEnabledLayerNames;
  uint32_t enabledExtensionCount;
  const char* const* ppEnabledExtensionNames;
  const void* pEnabledFeatures;
};

struct VkExtensionProperties {
  char extensionName[256];
  uint32_t specVersion;
};

// Mirrors of NVSDK_NGX_Resource_VK and its image view member (nvsdk_ngx_defs_vk.h includes <vulkan/vulkan.h>).
struct VkImageSubresourceRange {
  uint32_t aspectMask;
  uint32_t baseMipLevel;
  uint32_t levelCount;
  uint32_t baseArrayLayer;
  uint32_t layerCount;
};

struct NgxImageViewInfoVk {
  uint64_t image_view;
  uint64_t image;
  VkImageSubresourceRange subresource_range;
  uint32_t format;
  uint32_t width;
  uint32_t height;
};

struct NgxResourceVk {
  NgxImageViewInfoVk image_view_info;
  int32_t type;  // NVSDK_NGX_RESOURCE_VK_TYPE_VK_IMAGEVIEW
  bool read_write;
};

static_assert(sizeof(void*) == 8, "poptrilogy::ngx mirrors the x64 Vulkan ABI");
static_assert(sizeof(VkDeviceCreateInfo) == 72);
static_assert(sizeof(VkExtensionProperties) == 260);
static_assert(sizeof(NgxImageViewInfoVk) == 48);
static_assert(sizeof(NgxResourceVk) == 56);

constexpr int32_t VK_SUCCESS = 0;
constexpr int32_t NGX_RESOURCE_VK_TYPE_VK_IMAGEVIEW = 0;  // NVSDK_NGX_Resource_VK_Type
constexpr DWORD RRF_SUBKEY_WOW64_64KEY_FLAG = 0x00010000;  // RRF_SUBKEY_WOW64_64KEY
constexpr uint32_t VK_IMAGE_ASPECT_COLOR_BIT = 0x1;
constexpr uint32_t VK_IMAGE_ASPECT_DEPTH_BIT = 0x2;

using GetInstanceProcAddrFunction = void*(__stdcall*)(void* instance, const char* name);
using GetDeviceProcAddrFunction = void*(__stdcall*)(void* device, const char* name);
using CreateDeviceFunction = int32_t(__stdcall*)(void* physical_device, const VkDeviceCreateInfo* create_info,
                                                 const void* allocator, void** device);
using EnumerateDeviceExtensionPropertiesFunction = int32_t(__stdcall*)(void* physical_device, const char* layer_name,
                                                                       uint32_t* property_count,
                                                                       VkExtensionProperties* properties);
using DeviceWaitIdleFunction = int32_t(__stdcall*)(void* device);

using NgxInitFunction = NVSDK_NGX_Result(NVSDK_CONV*)(const char* project_id, NVSDK_NGX_EngineType engine_type,
                                                       const char* engine_version, const wchar_t* data_path,
                                                       void* instance, void* physical_device, void* device,
                                                       GetInstanceProcAddrFunction get_instance_proc_addr,
                                                       GetDeviceProcAddrFunction get_device_proc_addr,
                                                       NVSDK_NGX_Version version,
                                                       const NVSDK_NGX_FeatureCommonInfo* feature_info);
using NgxLegacyInitFunction = NVSDK_NGX_Result(NVSDK_CONV*)(unsigned long long application_id, const wchar_t* data_path,
                                                             void* instance, void* physical_device, void* device,
                                                             GetInstanceProcAddrFunction get_instance_proc_addr,
                                                             GetDeviceProcAddrFunction get_device_proc_addr,
                                                             NVSDK_NGX_Version version,
                                                             const NVSDK_NGX_FeatureCommonInfo* feature_info);
using NgxGetParametersFunction = NVSDK_NGX_Result(NVSDK_CONV*)(NVSDK_NGX_Parameter** parameters);
using NgxDestroyParametersFunction = NVSDK_NGX_Result(NVSDK_CONV*)(NVSDK_NGX_Parameter* parameters);
using NgxCreateFeatureFunction = NVSDK_NGX_Result(NVSDK_CONV*)(void* device, void* command_buffer,
                                                                NVSDK_NGX_Feature feature, NVSDK_NGX_Parameter* parameters,
                                                                NVSDK_NGX_Handle** handle);
using NgxEvaluateFeatureFunction = NVSDK_NGX_Result(NVSDK_CONV*)(void* command_buffer, const NVSDK_NGX_Handle* handle,
                                                                  const NVSDK_NGX_Parameter* parameters, void* callback);
using NgxReleaseFeatureFunction = NVSDK_NGX_Result(NVSDK_CONV*)(NVSDK_NGX_Handle* handle);
using NgxShutdownFunction = NVSDK_NGX_Result(NVSDK_CONV*)(void* device);

// Extensions NGX's DLSS needs on the device; appended to the game's vkCreateDevice when supported.
constexpr std::array WANTED_DEVICE_EXTENSIONS = {
    "VK_NVX_binary_import",
    "VK_NVX_image_view_handle",
    "VK_KHR_push_descriptor",
    "VK_NVX_multiview_per_view_attributes",
};

inline GetInstanceProcAddrFunction original_get_instance_proc_addr = nullptr;
inline CreateDeviceFunction original_create_device = nullptr;
inline EnumerateDeviceExtensionPropertiesFunction enumerate_device_extension_properties = nullptr;
inline DeviceWaitIdleFunction device_wait_idle = nullptr;
inline GetInstanceProcAddrFunction loader_get_instance_proc_addr = nullptr;
inline GetDeviceProcAddrFunction loader_get_device_proc_addr = nullptr;

inline std::atomic<void*> captured_instance = nullptr;
inline std::atomic<void*> created_physical_device = nullptr;
inline std::atomic<void*> created_device = nullptr;
// Device NGX finished (or failed) initializing for; the fast path of IsReady() compares against it.
inline std::atomic<uint64_t> initialized_device = 0;
inline std::atomic_bool dlss_available = false;

inline std::mutex mutex;
inline HMODULE ngx_module = nullptr;
inline NgxInitFunction ngx_init = nullptr;
inline NgxLegacyInitFunction ngx_legacy_init = nullptr;
inline NgxGetParametersFunction ngx_get_capability_parameters = nullptr;
inline NgxGetParametersFunction ngx_allocate_parameters = nullptr;
inline NgxDestroyParametersFunction ngx_destroy_parameters = nullptr;
inline NgxCreateFeatureFunction ngx_create_feature = nullptr;
inline NgxEvaluateFeatureFunction ngx_evaluate_feature = nullptr;
inline NgxReleaseFeatureFunction ngx_release_feature = nullptr;
inline NgxShutdownFunction ngx_shutdown = nullptr;

inline NVSDK_NGX_Parameter* parameters = nullptr;
inline NVSDK_NGX_Handle* feature_handle = nullptr;
inline DlssCreateInfo feature_info = {};
inline void* initialized_device_handle = nullptr;
inline std::wstring executable_directory;

inline void Log(reshade::log::level level, const std::string& message) {
  reshade::log::message(level, ("poptrilogy: ngx: " + message).c_str());
}

inline void* __stdcall HookedGetInstanceProcAddr(void* instance, const char* name) {
  if (instance != nullptr) {
    void* expected = nullptr;
    if (captured_instance.compare_exchange_strong(expected, instance)) {
      Log(reshade::log::level::info, std::format("VkInstance captured: {:p}", instance));
    }
  }
  return original_get_instance_proc_addr(instance, name);
}

inline int32_t __stdcall HookedCreateDevice(void* physical_device, const VkDeviceCreateInfo* create_info,
                                            const void* allocator, void** device) {
  std::vector<const char*> extensions(create_info->ppEnabledExtensionNames,
                                      create_info->ppEnabledExtensionNames + create_info->enabledExtensionCount);
  std::string appended;

  uint32_t supported_count = 0;
  std::vector<VkExtensionProperties> supported;
  if (enumerate_device_extension_properties != nullptr
      && enumerate_device_extension_properties(physical_device, nullptr, &supported_count, nullptr) == VK_SUCCESS) {
    supported.resize(supported_count);
    if (enumerate_device_extension_properties(physical_device, nullptr, &supported_count, supported.data()) != VK_SUCCESS) {
      supported.clear();
    }
  }

  for (const char* wanted : WANTED_DEVICE_EXTENSIONS) {
    const bool already_enabled = std::ranges::any_of(extensions, [&](const char* enabled) { return std::strcmp(enabled, wanted) == 0; });
    const bool is_supported = std::ranges::any_of(supported, [&](const VkExtensionProperties& property) {
      return std::strcmp(property.extensionName, wanted) == 0;
    });
    if (already_enabled || !is_supported) continue;
    extensions.push_back(wanted);
    appended += std::format("{}{}", (appended.empty() ? "" : ", "), wanted);
  }

  VkDeviceCreateInfo modified = *create_info;
  modified.enabledExtensionCount = static_cast<uint32_t>(extensions.size());
  modified.ppEnabledExtensionNames = extensions.data();

  const int32_t result = original_create_device(physical_device, (appended.empty() ? create_info : &modified), allocator, device);
  Log(reshade::log::level::info,
      std::format("vkCreateDevice result {}, extensions appended: {}", result, (appended.empty() ? "none" : appended)));
  if (result == VK_SUCCESS && device != nullptr) {
    created_physical_device = physical_device;
    created_device = *device;
  }
  return result;
}

inline NgxResourceVk MakeResource(const DlssImage& image, uint32_t aspect_mask, bool read_write) {
  return {
      .image_view_info =
          {
              .image_view = image.view,
              .image = image.image,
              .subresource_range = {.aspectMask = aspect_mask, .baseMipLevel = 0, .levelCount = 1, .baseArrayLayer = 0, .layerCount = 1},
              .format = image.format,
              .width = image.width,
              .height = image.height,
          },
      .type = NGX_RESOURCE_VK_TYPE_VK_IMAGEVIEW,
      .read_write = read_write,
  };
}

// Caller holds the mutex.
inline void ReleaseFeatureLocked() {
  if (feature_handle == nullptr) return;
  if (device_wait_idle != nullptr) {
    device_wait_idle(initialized_device_handle);
  }
  ngx_release_feature(feature_handle);
  feature_handle = nullptr;
}

}  // namespace internal

inline void Install() {
  const HMODULE vulkan_module = GetModuleHandleW(L"vulkan-1.dll");
  if (vulkan_module == nullptr) {
    internal::Log(reshade::log::level::warning, "vulkan-1.dll is not loaded, detours not installed");
    return;
  }

  internal::loader_get_instance_proc_addr =
      reinterpret_cast<internal::GetInstanceProcAddrFunction>(GetProcAddress(vulkan_module, "vkGetInstanceProcAddr"));
  internal::loader_get_device_proc_addr =
      reinterpret_cast<internal::GetDeviceProcAddrFunction>(GetProcAddress(vulkan_module, "vkGetDeviceProcAddr"));
  internal::enumerate_device_extension_properties = reinterpret_cast<internal::EnumerateDeviceExtensionPropertiesFunction>(
      GetProcAddress(vulkan_module, "vkEnumerateDeviceExtensionProperties"));
  internal::device_wait_idle = reinterpret_cast<internal::DeviceWaitIdleFunction>(GetProcAddress(vulkan_module, "vkDeviceWaitIdle"));

  std::wstring module_path(MAX_PATH, L'\0');
  module_path.resize(GetModuleFileNameW(nullptr, module_path.data(), static_cast<DWORD>(module_path.size())));
  internal::executable_directory = module_path.substr(0, module_path.find_last_of(L"\\/"));

  try {
    const auto result = renodx::utils::detour::Install(
        vulkan_module,
        std::array{
            renodx::utils::detour::Export("vkGetInstanceProcAddr", &internal::original_get_instance_proc_addr,
                                          &internal::HookedGetInstanceProcAddr),
            renodx::utils::detour::Export("vkCreateDevice", &internal::original_create_device, &internal::HookedCreateDevice),
        });
    internal::Log(result.Complete() ? reshade::log::level::info : reshade::log::level::warning,
                  std::format("detours installed {}/{} (missing {}, failed {})", result.Active(), result.requested, result.missing,
                              result.failed));
  } catch (const std::exception& error) {
    internal::Log(reshade::log::level::error, std::format("detour failed: {}", error.what()));
  }
}

// Lazily initializes NGX for vk_device; true when DLSS Super Resolution is available.
inline bool IsReady(uint64_t vk_device) {
  if (internal::initialized_device.load(std::memory_order_acquire) == vk_device) return internal::dlss_available;
  if (vk_device == 0) return false;

  const std::scoped_lock lock(internal::mutex);
  if (internal::initialized_device.load(std::memory_order_acquire) == vk_device) return internal::dlss_available;

  // Whatever happens below is final for this device; a failed init is not retried every frame.
  internal::dlss_available = false;
  auto* const device = reinterpret_cast<void*>(vk_device);
  auto* const instance = internal::captured_instance.load();
  auto* const physical_device = internal::created_physical_device.load();
  if (instance == nullptr || physical_device == nullptr || internal::loader_get_instance_proc_addr == nullptr
      || internal::loader_get_device_proc_addr == nullptr) {
    internal::Log(reshade::log::level::warning, std::format("cannot initialize, missing instance {:p} or physical device {:p}", instance, physical_device));
    internal::initialized_device.store(vk_device, std::memory_order_release);
    return false;
  }
  if (device != internal::created_device.load()) {
    internal::Log(reshade::log::level::warning, std::format("device {:p} differs from the device created by the game ({:p})", device, internal::created_device.load()));
  }

  if (internal::ngx_module == nullptr) {
    const auto read_registry_string = [](const wchar_t* sub_key, const wchar_t* value_name) {
      std::wstring value(MAX_PATH, L'\0');
      DWORD size_bytes = static_cast<DWORD>(value.size() * sizeof(wchar_t));
      const LSTATUS status = RegGetValueW(HKEY_LOCAL_MACHINE, sub_key, value_name, RRF_RT_REG_SZ | internal::RRF_SUBKEY_WOW64_64KEY_FLAG, nullptr,
                                          value.data(), &size_bytes);
      if (status != ERROR_SUCCESS) return std::wstring();
      value.resize((size_bytes / sizeof(wchar_t)) - 1);
      return value;
    };

    std::wstring path = read_registry_string(L"SOFTWARE\\NVIDIA Corporation\\Global\\NGXCore", L"FullPath");
    if (path.empty()) {
      path = read_registry_string(L"SYSTEM\\CurrentControlSet\\Services\\nvlddmkm\\NGXCore", L"NGXPath");
    }
    if (!path.ends_with(L".dll")) {
      path += (path.empty() ? L"_nvngx.dll" : L"\\_nvngx.dll");
    }

    const std::string narrow_path(path.begin(), path.end());
    internal::ngx_module = LoadLibraryExW(path.c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
    internal::Log(internal::ngx_module == nullptr ? reshade::log::level::warning : reshade::log::level::info,
                  std::format("_nvngx path {} ({})", narrow_path, (internal::ngx_module == nullptr ? "load failed" : "loaded")));
    if (internal::ngx_module == nullptr) {
      internal::initialized_device.store(vk_device, std::memory_order_release);
      return false;
    }

    const auto resolve = [](const char* name) { return reinterpret_cast<void*>(GetProcAddress(internal::ngx_module, name)); };
    internal::ngx_init = reinterpret_cast<internal::NgxInitFunction>(resolve("NVSDK_NGX_VULKAN_Init_ProjectID_Ext"));
    internal::ngx_legacy_init = reinterpret_cast<internal::NgxLegacyInitFunction>(resolve("NVSDK_NGX_VULKAN_Init_Ext2"));
    internal::ngx_get_capability_parameters =
        reinterpret_cast<internal::NgxGetParametersFunction>(resolve("NVSDK_NGX_VULKAN_GetCapabilityParameters"));
    internal::ngx_allocate_parameters =
        reinterpret_cast<internal::NgxGetParametersFunction>(resolve("NVSDK_NGX_VULKAN_AllocateParameters"));
    internal::ngx_destroy_parameters =
        reinterpret_cast<internal::NgxDestroyParametersFunction>(resolve("NVSDK_NGX_VULKAN_DestroyParameters"));
    internal::ngx_create_feature = reinterpret_cast<internal::NgxCreateFeatureFunction>(resolve("NVSDK_NGX_VULKAN_CreateFeature1"));
    internal::ngx_evaluate_feature = reinterpret_cast<internal::NgxEvaluateFeatureFunction>(resolve("NVSDK_NGX_VULKAN_EvaluateFeature_C"));
    if (internal::ngx_evaluate_feature == nullptr) {
      internal::ngx_evaluate_feature = reinterpret_cast<internal::NgxEvaluateFeatureFunction>(resolve("NVSDK_NGX_VULKAN_EvaluateFeature"));
    }
    internal::ngx_release_feature = reinterpret_cast<internal::NgxReleaseFeatureFunction>(resolve("NVSDK_NGX_VULKAN_ReleaseFeature"));
    internal::ngx_shutdown = reinterpret_cast<internal::NgxShutdownFunction>(resolve("NVSDK_NGX_VULKAN_Shutdown1"));
  }

  const bool resolved = (internal::ngx_init != nullptr || internal::ngx_legacy_init != nullptr)
                        && internal::ngx_get_capability_parameters != nullptr && internal::ngx_allocate_parameters != nullptr
                        && internal::ngx_destroy_parameters != nullptr && internal::ngx_create_feature != nullptr
                        && internal::ngx_evaluate_feature != nullptr && internal::ngx_release_feature != nullptr
                        && internal::ngx_shutdown != nullptr;
  if (!resolved) {
    internal::Log(reshade::log::level::warning, std::format("_nvngx.dll is missing exports (init {}, legacy init {}, caps {}, alloc {}, destroy {}, create {}, evaluate {}, release {}, shutdown {})",
                                                            internal::ngx_init != nullptr, internal::ngx_legacy_init != nullptr,
                                                            internal::ngx_get_capability_parameters != nullptr,
                                                            internal::ngx_allocate_parameters != nullptr,
                                                            internal::ngx_destroy_parameters != nullptr,
                                                            internal::ngx_create_feature != nullptr,
                                                            internal::ngx_evaluate_feature != nullptr,
                                                            internal::ngx_release_feature != nullptr, internal::ngx_shutdown != nullptr));
    internal::initialized_device.store(vk_device, std::memory_order_release);
    return false;
  }

  // The runtime searches the executable folder (nvngx_dlss.dll) in addition to the driver store.
  const std::array<const wchar_t*, 1> feature_paths = {internal::executable_directory.c_str()};
  NVSDK_NGX_FeatureCommonInfo common_info = {};
  common_info.PathListInfo = {.Path = feature_paths.data(), .Length = static_cast<unsigned int>(feature_paths.size())};

  const NVSDK_NGX_Result init_result =
      (internal::ngx_init != nullptr
           ? internal::ngx_init("ac659ed4-2c04-5e1b-a63c-a3b3a22b274b", NVSDK_NGX_ENGINE_TYPE_CUSTOM, "1.0", internal::executable_directory.c_str(), instance,
                                physical_device, device, internal::loader_get_instance_proc_addr,
                                internal::loader_get_device_proc_addr, NVSDK_NGX_Version_API, &common_info)
           : internal::ngx_legacy_init(0x52656E6F, internal::executable_directory.c_str(), instance, physical_device, device,
                                       internal::loader_get_instance_proc_addr, internal::loader_get_device_proc_addr,
                                       NVSDK_NGX_Version_API, &common_info));
  internal::Log(NVSDK_NGX_FAILED(init_result) ? reshade::log::level::warning : reshade::log::level::info,
                std::format("init ({}) result {:#010x}", (internal::ngx_init != nullptr ? "ProjectID" : "legacy"), static_cast<uint32_t>(init_result)));
  if (NVSDK_NGX_FAILED(init_result)) {
    internal::initialized_device.store(vk_device, std::memory_order_release);
    return false;
  }

  NVSDK_NGX_Parameter* capabilities = nullptr;
  const NVSDK_NGX_Result capabilities_result = internal::ngx_get_capability_parameters(&capabilities);
  int available = 0;
  int needs_updated_driver = 0;
  unsigned int min_driver_major = 0;
  unsigned int min_driver_minor = 0;
  int feature_init_result = 0;
  if (!NVSDK_NGX_FAILED(capabilities_result) && capabilities != nullptr) {
    capabilities->Get(NVSDK_NGX_Parameter_SuperSampling_Available, &available);
    capabilities->Get(NVSDK_NGX_Parameter_SuperSampling_NeedsUpdatedDriver, &needs_updated_driver);
    capabilities->Get(NVSDK_NGX_Parameter_SuperSampling_MinDriverVersionMajor, &min_driver_major);
    capabilities->Get(NVSDK_NGX_Parameter_SuperSampling_MinDriverVersionMinor, &min_driver_minor);
    capabilities->Get(NVSDK_NGX_Parameter_SuperSampling_FeatureInitResult, &feature_init_result);
  }
  internal::Log(available != 0 ? reshade::log::level::info : reshade::log::level::warning,
                std::format("DLSS available {}, needs updated driver {}, min driver {}.{}, feature init result {:#010x}, capability query {:#010x}",
                            available, needs_updated_driver, min_driver_major, min_driver_minor, static_cast<uint32_t>(feature_init_result),
                            static_cast<uint32_t>(capabilities_result)));

  const NVSDK_NGX_Result allocate_result = internal::ngx_allocate_parameters(&internal::parameters);
  if (available != 0 && (NVSDK_NGX_FAILED(allocate_result) || internal::parameters == nullptr)) {
    internal::Log(reshade::log::level::warning, std::format("AllocateParameters failed {:#010x}", static_cast<uint32_t>(allocate_result)));
    available = 0;
  }

  internal::initialized_device_handle = device;
  internal::dlss_available = (available != 0);
  internal::initialized_device.store(vk_device, std::memory_order_release);
  return internal::dlss_available;
}

// (Re)creates the DLSS feature when info differs from the current one. Must be recorded on a command buffer that
// is submitted before the first evaluate.
inline bool CreateOrUpdateDlss(uint64_t vk_command_buffer, const DlssCreateInfo& info) {
  const std::scoped_lock lock(internal::mutex);
  if (!internal::dlss_available || internal::parameters == nullptr) return false;
  if (internal::feature_handle != nullptr && info == internal::feature_info) return true;

  internal::ReleaseFeatureLocked();

  int create_flags = NVSDK_NGX_DLSS_Feature_Flags_None;
  if (info.hdr) create_flags |= NVSDK_NGX_DLSS_Feature_Flags_IsHDR;
  if (info.mv_low_res) create_flags |= NVSDK_NGX_DLSS_Feature_Flags_MVLowRes;
  if (info.mv_jittered) create_flags |= NVSDK_NGX_DLSS_Feature_Flags_MVJittered;
  if (info.depth_inverted) create_flags |= NVSDK_NGX_DLSS_Feature_Flags_DepthInverted;
  if (info.auto_exposure) create_flags |= NVSDK_NGX_DLSS_Feature_Flags_AutoExposure;

  NVSDK_NGX_Parameter* const params = internal::parameters;
  params->Set(NVSDK_NGX_Parameter_CreationNodeMask, 1u);
  params->Set(NVSDK_NGX_Parameter_VisibilityNodeMask, 1u);
  params->Set(NVSDK_NGX_Parameter_Width, info.render_width);
  params->Set(NVSDK_NGX_Parameter_Height, info.render_height);
  params->Set(NVSDK_NGX_Parameter_OutWidth, info.output_width);
  params->Set(NVSDK_NGX_Parameter_OutHeight, info.output_height);
  params->Set(NVSDK_NGX_Parameter_PerfQualityValue, info.quality);
  params->Set(NVSDK_NGX_Parameter_DLSS_Feature_Create_Flags, create_flags);
  params->Set(NVSDK_NGX_Parameter_DLSS_Enable_Output_Subrects, 0);

  const NVSDK_NGX_Result result =
      internal::ngx_create_feature(internal::initialized_device_handle, reinterpret_cast<void*>(vk_command_buffer),
                                   NVSDK_NGX_Feature_SuperSampling, params, &internal::feature_handle);
  const bool created = !NVSDK_NGX_FAILED(result) && internal::feature_handle != nullptr;
  internal::Log(created ? reshade::log::level::info : reshade::log::level::warning,
                std::format("DLSS feature create {}x{} -> {}x{} quality {} flags {:#x} result {:#010x}", info.render_width,
                            info.render_height, info.output_width, info.output_height, info.quality, create_flags,
                            static_cast<uint32_t>(result)));
  if (!created) {
    internal::feature_handle = nullptr;
    return false;
  }
  internal::feature_info = info;
  return true;
}

inline bool EvaluateDlss(uint64_t vk_command_buffer, const DlssEvalInfo& info) {
  const std::scoped_lock lock(internal::mutex);
  if (internal::feature_handle == nullptr || internal::parameters == nullptr) return false;
  if (info.color.image == 0 || info.depth.image == 0 || info.motion.image == 0 || info.output.image == 0) return false;

  auto color = internal::MakeResource(info.color, internal::VK_IMAGE_ASPECT_COLOR_BIT, false);
  auto depth = internal::MakeResource(info.depth, internal::VK_IMAGE_ASPECT_DEPTH_BIT, false);
  auto motion = internal::MakeResource(info.motion, internal::VK_IMAGE_ASPECT_COLOR_BIT, false);
  auto output = internal::MakeResource(info.output, internal::VK_IMAGE_ASPECT_COLOR_BIT, true);
  auto exposure = internal::MakeResource(info.exposure, internal::VK_IMAGE_ASPECT_COLOR_BIT, false);

  NVSDK_NGX_Parameter* const params = internal::parameters;
  params->Set(NVSDK_NGX_Parameter_Color, static_cast<void*>(&color));
  params->Set(NVSDK_NGX_Parameter_Output, static_cast<void*>(&output));
  params->Set(NVSDK_NGX_Parameter_Depth, static_cast<void*>(&depth));
  params->Set(NVSDK_NGX_Parameter_MotionVectors, static_cast<void*>(&motion));
  params->Set(NVSDK_NGX_Parameter_ExposureTexture, (info.exposure.image != 0 ? static_cast<void*>(&exposure) : nullptr));
  params->Set(NVSDK_NGX_Parameter_Jitter_Offset_X, info.jitter_x);
  params->Set(NVSDK_NGX_Parameter_Jitter_Offset_Y, info.jitter_y);
  params->Set(NVSDK_NGX_Parameter_Sharpness, 0.0f);
  params->Set(NVSDK_NGX_Parameter_Reset, (info.reset ? 1 : 0));
  params->Set(NVSDK_NGX_Parameter_MV_Scale_X, (info.mv_scale_x == 0.0f ? 1.0f : info.mv_scale_x));
  params->Set(NVSDK_NGX_Parameter_MV_Scale_Y, (info.mv_scale_y == 0.0f ? 1.0f : info.mv_scale_y));
  params->Set(NVSDK_NGX_Parameter_DLSS_Render_Subrect_Dimensions_Width, info.render_width);
  params->Set(NVSDK_NGX_Parameter_DLSS_Render_Subrect_Dimensions_Height, info.render_height);
  params->Set(NVSDK_NGX_Parameter_DLSS_Pre_Exposure, (info.pre_exposure == 0.0f ? 1.0f : info.pre_exposure));
  params->Set(NVSDK_NGX_Parameter_DLSS_Exposure_Scale, 1.0f);

  const NVSDK_NGX_Result result =
      internal::ngx_evaluate_feature(reinterpret_cast<void*>(vk_command_buffer), internal::feature_handle, params, nullptr);
  const bool succeeded = !NVSDK_NGX_FAILED(result);

  static std::atomic_bool logged_first = false;
  static std::atomic_bool logged_failure = false;
  if (!logged_first.exchange(true)) {
    internal::Log(succeeded ? reshade::log::level::info : reshade::log::level::warning,
                  std::format("first DLSS evaluate result {:#010x}", static_cast<uint32_t>(result)));
  } else if (!succeeded && !logged_failure.exchange(true)) {
    internal::Log(reshade::log::level::warning, std::format("DLSS evaluate failed {:#010x}", static_cast<uint32_t>(result)));
  }
  return succeeded;
}

inline void Shutdown() {
  const std::scoped_lock lock(internal::mutex);
  internal::ReleaseFeatureLocked();
  if (internal::parameters != nullptr && internal::ngx_destroy_parameters != nullptr) {
    internal::ngx_destroy_parameters(internal::parameters);
    internal::parameters = nullptr;
  }
  if (internal::dlss_available && internal::ngx_shutdown != nullptr) {
    internal::ngx_shutdown(internal::initialized_device_handle);
  }
  internal::dlss_available = false;
  internal::initialized_device.store(0, std::memory_order_release);
  internal::initialized_device_handle = nullptr;
}

}  // namespace poptrilogy::ngx
