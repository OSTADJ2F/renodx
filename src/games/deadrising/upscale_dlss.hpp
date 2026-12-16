/*
 * Copyright (C) 2026 Carlos Lopez
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include <windows.h>

#include <d3d11.h>

#include <include/reshade.hpp>

#include <nvsdk_ngx.h>
#include <nvsdk_ngx_helpers.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <format>
#include <string>
#include <utility>

#include "./mv_fill.hpp"
#include "./upscale_patch.hpp"

// The NGX static libraries sit in external/DLSS; the path is relative to the linker's working directory (the CMake build directory, which
// is a child of the checkout root) because the build files cannot be edited from a game folder. The static-CRT variant matches the
// CMake runtime (/MT, /MTd in Debug); the _d variants are /MD.
#ifdef _DEBUG
#pragma comment(lib, "../external/DLSS/lib/Windows_x86_64/x64/nvsdk_ngx_s_dbg.lib")
#else
#pragma comment(lib, "../external/DLSS/lib/Windows_x86_64/x64/nvsdk_ngx_s.lib")
#endif

// DLSS (NGX, D3D11) for the render-size scene. Follows the NVIDIA DLSS Programming Guide (310.x) in the order of its integration steps (3.2):
// init (5.2), capability query (5.2.6), optimal settings (5.2.8), feature creation (5.3), evaluation (5.4), release and shutdown (5.5/5.6).
// Everything runs on the render thread (the NGX API is not thread safe, 5.2.4). The scene sits in the top-left R rectangle of screen-size
// targets, so evaluation passes InRenderSubrectDimensions = R (3.2.2) and zero subrect bases.
namespace deadrising_upscale {

namespace internal {

constexpr const char* NGX_PROJECT_ID = "5d2f1c8e-3a47-4b9d-9e61-7c0a4f2b8d13";  // GUID-like generic project ID (5.2.1), engine type CUSTOM (5.2.2)
constexpr const char* NGX_ENGINE_VERSION = "1.0";
constexpr const wchar_t* DLSS_DLL_NAME = L"nvngx_dlss.dll";
constexpr uint32_t MIN_TARGET_WIDTH = 64;  // 5.3 limitation
constexpr uint32_t MIN_TARGET_HEIGHT = 32;
constexpr uint32_t MAX_CONSECUTIVE_EVAL_FAILURES = 5;
constexpr float MIP_BIAS_EPSILON = 0.f;
constexpr auto DLSS_OUTPUT_FORMAT = reshade::api::format::r16g16b16a16_float;  // 3.3: RGBA16F is the recommended format for the output

struct DlssState {
  reshade::api::device* device = nullptr;
  ID3D11Device* native_device = nullptr;
  bool init_attempted = false;
  bool ngx_initialized = false;
  bool available = false;
  std::string reason = "not initialized yet";
  NVSDK_NGX_Parameter* capability = nullptr;
  NVSDK_NGX_Parameter* params = nullptr;
  NVSDK_NGX_Handle* feature = nullptr;
  RenderSize created_screen;
  RenderSize created_render;
  NVSDK_NGX_PerfQuality_Value created_quality = NVSDK_NGX_PerfQuality_Value_DLAA;
  reshade::api::resource output;
  uint64_t last_eval_frame = 0;
  bool fresh_feature = false;
  uint32_t consecutive_failures = 0;
  bool first_eval_logged = false;
  bool no_mv_logged = false;
};
inline DlssState dlss;

inline std::string NgxResultText(NVSDK_NGX_Result result) {
  std::string text = std::format("{:#010x}", static_cast<uint32_t>(result));
  const wchar_t* wide = GetNGXResultAsString(result);
  if (wide != nullptr) {
    std::array<char, 128> narrow = {};
    const int length = WideCharToMultiByte(CP_UTF8, 0, wide, -1, narrow.data(), static_cast<int>(narrow.size()) - 1, nullptr, nullptr);
    if (length > 0) text += std::format(" ({})", narrow.data());
  }
  return text;
}

inline std::filesystem::path ExeDirectory() {
  std::array<wchar_t, MAX_PATH> path = {};
  GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
  return std::filesystem::path(path.data()).parent_path();
}

inline bool DlssDllPresent() {
  std::error_code error;
  return std::filesystem::exists(ExeDirectory() / DLSS_DLL_NAME, error);
}

inline void MarkDlssUnavailable(std::string reason) {
  dlss.available = false;
  dlss.reason = std::move(reason);
  dlss_unavailable.store(true);
  Log(reshade::log::level::warning, std::format("DLSS unavailable: {}", dlss.reason));
}

// DLSS Programming Guide 3.7.1.1 scaling ratios -> PerfQualityValue (3.2.1); DLAA when render equals the target.
inline NVSDK_NGX_PerfQuality_Value QualityForRatio(const RenderSize& screen, const RenderSize& render) {
  const float scale = static_cast<float>(screen.width) / static_cast<float>(render.width);
  if (scale < 1.25f) return NVSDK_NGX_PerfQuality_Value_DLAA;
  if (scale < 1.6f) return NVSDK_NGX_PerfQuality_Value_MaxQuality;  // 1.5x
  if (scale < 1.85f) return NVSDK_NGX_PerfQuality_Value_Balanced;   // 1.724x
  if (scale < 2.5f) return NVSDK_NGX_PerfQuality_Value_MaxPerf;     // 2.0x
  return NVSDK_NGX_PerfQuality_Value_UltraPerformance;              // 3.0x
}

inline void ReleaseDlssFeature() {
  if (dlss.feature != nullptr) {
    const NVSDK_NGX_Result result = NVSDK_NGX_D3D11_ReleaseFeature(dlss.feature);  // 5.5
    if (NVSDK_NGX_FAILED(result)) Log(reshade::log::level::warning, std::format("DLSS ReleaseFeature failed: {}", NgxResultText(result)));
    dlss.feature = nullptr;
  }
  if (dlss.output.handle != 0) {
    dlss.device->destroy_resource(dlss.output);
    dlss.output = {0};
  }
  dlss.created_screen = {};
  dlss.created_render = {};
}

// Steps 1, 2 (5.2, 5.2.6): NGX init with a project ID, then the capability query. Sets the availability and its reason.
inline void InitDlss(reshade::api::device* device) {
  dlss.init_attempted = true;
  dlss.device = device;
  if (!DlssDllPresent()) {
    MarkDlssUnavailable("nvngx_dlss.dll is not next to the game executable");
    return;
  }
  // ReShade's native handle is the real D3D11 device (the pointer NativeFromReShadeProxy would return), which NGX needs.
  dlss.native_device = reinterpret_cast<ID3D11Device*>(device->get_native());
  std::error_code error;
  const std::filesystem::path data_path = std::filesystem::temp_directory_path(error) / L"renodx-deadrising-ngx";  // NGX logs; write access required (5.2)
  std::filesystem::create_directories(data_path, error);
  NVSDK_NGX_Result result = NVSDK_NGX_D3D11_Init_with_ProjectID(NGX_PROJECT_ID, NVSDK_NGX_ENGINE_TYPE_CUSTOM, NGX_ENGINE_VERSION, data_path.c_str(), dlss.native_device, nullptr,
                                                                 NVSDK_NGX_Version_API);
  Log(reshade::log::level::info, std::format("NGX init (project ID, engine type CUSTOM, SDK API {:#x}): {}", static_cast<uint32_t>(NVSDK_NGX_Version_API), NgxResultText(result)));
  if (NVSDK_NGX_FAILED(result)) {
    MarkDlssUnavailable(std::format("NGX init failed: {}", NgxResultText(result)));
    return;
  }
  dlss.ngx_initialized = true;

  result = NVSDK_NGX_D3D11_GetCapabilityParameters(&dlss.capability);
  if (NVSDK_NGX_FAILED(result) || dlss.capability == nullptr) {
    dlss.capability = nullptr;
    MarkDlssUnavailable(std::format("NGX capability query failed: {}", NgxResultText(result)));
    return;
  }
  int needs_updated_driver = 0;
  int supported = 0;
  int init_result = 0;
  unsigned int min_driver_major = 0;
  unsigned int min_driver_minor = 0;
  const NVSDK_NGX_Result driver_result = dlss.capability->Get(NVSDK_NGX_Parameter_SuperSampling_NeedsUpdatedDriver, &needs_updated_driver);
  dlss.capability->Get(NVSDK_NGX_Parameter_SuperSampling_MinDriverVersionMajor, &min_driver_major);
  dlss.capability->Get(NVSDK_NGX_Parameter_SuperSampling_MinDriverVersionMinor, &min_driver_minor);
  const NVSDK_NGX_Result available_result = dlss.capability->Get(NVSDK_NGX_Parameter_SuperSampling_Available, &supported);
  const NVSDK_NGX_Result init_result_status = dlss.capability->Get(NVSDK_NGX_Parameter_SuperSampling_FeatureInitResult, &init_result);
  Log(reshade::log::level::info,
      std::format("DLSS capability: NeedsUpdatedDriver={} (query {}), MinDriver={}.{}, SuperSampling.Available={} (query {}), FeatureInitResult={} (query {})", needs_updated_driver,
                  NVSDK_NGX_SUCCEED(driver_result) ? "ok" : "failed", min_driver_major, min_driver_minor, supported, NVSDK_NGX_SUCCEED(available_result) ? "ok" : "failed",
                  init_result, NVSDK_NGX_SUCCEED(init_result_status) ? "ok" : "failed"));
  if (NVSDK_NGX_SUCCEED(driver_result) && needs_updated_driver != 0) {
    MarkDlssUnavailable(std::format("the NVIDIA driver is too old for DLSS (needs {}.{} or newer)", min_driver_major, min_driver_minor));
    return;
  }
  if (NVSDK_NGX_FAILED(available_result) || supported == 0) {
    MarkDlssUnavailable("DLSS is not available on this GPU or driver");
    return;
  }
  if (NVSDK_NGX_FAILED(init_result_status) || init_result == 0) {
    MarkDlssUnavailable("DLSS is denied for this application");
    return;
  }

  result = NVSDK_NGX_D3D11_AllocateParameters(&dlss.params);  // parameter map for feature creation and evaluation (5.3, 5.4)
  if (NVSDK_NGX_FAILED(result) || dlss.params == nullptr) {
    dlss.params = nullptr;
    MarkDlssUnavailable(std::format("NGX AllocateParameters failed: {}", NgxResultText(result)));
    return;
  }
  dlss.available = true;
  dlss.reason.clear();
  Log(reshade::log::level::info, "DLSS available");
}

// Steps 3, 4 (5.2.8, 5.3): optimal settings for (target, mode), then feature creation. Recreated whenever screen size, render size or mode change.
inline bool CreateDlssFeature(ID3D11DeviceContext* context, const RenderSize& screen, const RenderSize& render) {
  ReleaseDlssFeature();
  if (screen.width < MIN_TARGET_WIDTH || screen.height < MIN_TARGET_HEIGHT) {
    MarkDlssUnavailable(std::format("target {}x{} is below the DLSS minimum {}x{}", screen.width, screen.height, MIN_TARGET_WIDTH, MIN_TARGET_HEIGHT));
    return false;
  }
  const NVSDK_NGX_PerfQuality_Value quality = QualityForRatio(screen, render);
  unsigned int optimal_width = 0;
  unsigned int optimal_height = 0;
  unsigned int max_width = 0;
  unsigned int max_height = 0;
  unsigned int min_width = 0;
  unsigned int min_height = 0;
  float sharpness = 0.f;
  NVSDK_NGX_Result result = NGX_DLSS_GET_OPTIMAL_SETTINGS(dlss.capability, screen.width, screen.height, quality, &optimal_width, &optimal_height, &max_width, &max_height, &min_width,
                                                         &min_height, &sharpness);
  Log(reshade::log::level::info,
      std::format("DLSS optimal settings for {}x{} mode {}: optimal {}x{}, dynamic range {}x{} .. {}x{}, result {}", screen.width, screen.height, static_cast<int>(quality), optimal_width,
                  optimal_height, min_width, min_height, max_width, max_height, NgxResultText(result)));
  if (NVSDK_NGX_FAILED(result) || optimal_width == 0 || optimal_height == 0) {
    MarkDlssUnavailable(std::format("DLSS mode {} is not available for {}x{} ({})", static_cast<int>(quality), screen.width, screen.height, NgxResultText(result)));
    return false;
  }
  if (render.width < min_width || render.width > max_width || render.height < min_height || render.height > max_height) {
    Log(reshade::log::level::warning, std::format("render size {}x{} is outside the DLSS dynamic range; evaluation will fail with InvalidParameter (5.2.8)", render.width, render.height));
  }

  // 3.8.1 depth is standard (near 0, far 1): no DepthInverted. 3.6.2 motion vectors at render resolution: MVLowRes; unjittered (they come from the
  // matrices, jitter is a viewport shift): no MVJittered. 3.1.2 the scene is linear HDR: IsHDR. No exposure texture exists: AutoExposure (3.10).
  const int flags = NVSDK_NGX_DLSS_Feature_Flags_IsHDR | NVSDK_NGX_DLSS_Feature_Flags_MVLowRes | NVSDK_NGX_DLSS_Feature_Flags_AutoExposure;
  NVSDK_NGX_DLSS_Create_Params create = {};
  create.Feature.InWidth = optimal_width;  // passed exactly as the optimal settings call returned them (3.2.2)
  create.Feature.InHeight = optimal_height;
  create.Feature.InTargetWidth = screen.width;
  create.Feature.InTargetHeight = screen.height;
  create.Feature.InPerfQualityValue = quality;
  create.InFeatureCreateFlags = flags;
  create.InEnableOutputSubrects = false;
  result = NGX_D3D11_CREATE_DLSS_EXT(context, &dlss.feature, dlss.params, &create);
  Log(reshade::log::level::info,
      std::format("DLSS feature create: in {}x{} target {}x{} mode {} flags {:#x} (IsHDR|MVLowRes|AutoExposure; depth not inverted, MVs not jittered): {}", create.Feature.InWidth,
                  create.Feature.InHeight, create.Feature.InTargetWidth, create.Feature.InTargetHeight, static_cast<int>(quality), flags, NgxResultText(result)));
  if (NVSDK_NGX_FAILED(result)) {
    dlss.feature = nullptr;
    MarkDlssUnavailable(std::format("DLSS feature creation failed: {}", NgxResultText(result)));
    return false;
  }

  // Output: screen-size texture with unordered access (3.4: output in UAV state), copied into the scene color target after evaluation.
  const bool output_created = dlss.device->create_resource(
      reshade::api::resource_desc(screen.width, screen.height, 1, 1, DLSS_OUTPUT_FORMAT, 1, reshade::api::memory_heap::gpu_only,
                                  reshade::api::resource_usage::unordered_access | reshade::api::resource_usage::shader_resource | reshade::api::resource_usage::copy_source),
      nullptr, reshade::api::resource_usage::shader_resource, &dlss.output);
  if (!output_created) {
    ReleaseDlssFeature();
    MarkDlssUnavailable("DLSS output texture creation failed");
    return false;
  }
  dlss.created_screen = screen;
  dlss.created_render = render;
  dlss.created_quality = quality;
  dlss.fresh_feature = true;
  // 3.5: DlssMipLevelBias = NativeBias + log2(Render X / Display X) - 1 + epsilon. Applied to the material samplers at bind time by upscale_mip_bias.hpp; logged here for reference.
  Log(reshade::log::level::info,
      std::format("DLSS recommended material mip bias {:.3f} (log2({}/{}) - 1 + {}); applied at sampler bind time", std::log2(static_cast<float>(render.width) / static_cast<float>(screen.width)) - 1.f + MIP_BIAS_EPSILON,
                  render.width, screen.width, MIP_BIAS_EPSILON));
  return true;
}

}  // namespace internal

// Probes DLSS once per device (NGX init and capability query only, no feature) so the settings know the answer before DLSS is chosen. Call from
// the render thread at present, a safe point (5.2.4).
inline void ProbeDlss(reshade::api::device* device) {
  using namespace internal;
  if (!dlss.init_attempted && device->get_api() == reshade::api::device_api::d3d11) InitDlss(device);
}

// Reason text is empty while DLSS is usable. Until ProbeDlss runs only the DLL presence is known.
inline bool DlssAvailable(std::string* reason) {
  using namespace internal;
  std::string text;
  bool usable = true;
  if (dlss_unavailable.load()) {
    text = dlss.reason;
    usable = false;
  } else if (!dlss.init_attempted && !DlssDllPresent()) {
    text = "nvngx_dlss.dll is not next to the game executable";
    usable = false;
  }
  if (reason != nullptr) *reason = std::move(text);
  return usable;
}

// Evaluates DLSS from the top-left R rectangle of `color_resource` / `depth_resource` and writes the full screen-size result into
// `color_resource`. Returns false (nothing changed) when DLSS cannot run this frame so the caller falls back.
inline bool RunDlss(reshade::api::command_list* cmd_list, reshade::api::resource color_resource, reshade::api::resource depth_resource) {
  using namespace internal;
  using deadrising_mv::internal::render;
  if (dlss_unavailable.load()) return false;
  reshade::api::device* device = cmd_list->get_device();
  if (!dlss.init_attempted) InitDlss(device);
  if (!dlss.available || dlss.device != device) return false;

  const reshade::api::resource_view motion_view = deadrising_mv::FinalMvView();
  if (motion_view.handle == 0) {
    if (!std::exchange(dlss.no_mv_logged, true)) Log(reshade::log::level::warning, "DLSS skipped: the final motion vector texture was not written this frame");
    return false;
  }
  const reshade::api::resource motion_resource = device->get_resource_from_view(motion_view);

  auto* context = reinterpret_cast<ID3D11DeviceContext*>(cmd_list->get_native());
  const RenderSize screen = CurrentScreenSize();
  const RenderSize render_size = CurrentRenderSize();
  if (dlss.feature == nullptr || dlss.created_screen != screen || dlss.created_render != render_size || dlss.created_quality != QualityForRatio(screen, render_size)) {
    if (!CreateDlssFeature(context, screen, render_size)) return false;
  }

  // 3.13: reset on the first frame after a transition (camera cut / no previous camera from the fill pass), on a new feature, and after skipped frames.
  const bool reset = deadrising_mv::MvResetThisFrame() || dlss.fresh_feature || dlss.last_eval_frame + 1 != render.frame;

  NVSDK_NGX_D3D11_DLSS_Eval_Params eval = {};
  eval.Feature.pInColor = reinterpret_cast<ID3D11Resource*>(color_resource.handle);
  eval.Feature.pInOutput = reinterpret_cast<ID3D11Resource*>(dlss.output.handle);
  eval.pInDepth = reinterpret_cast<ID3D11Resource*>(depth_resource.handle);
  eval.pInMotionVectors = reinterpret_cast<ID3D11Resource*>(motion_resource.handle);
  eval.InJitterOffsetX = render_state.applied_jitter_x;  // 3.7.3: render pixels, same direction convention as the motion vectors
  eval.InJitterOffsetY = render_state.applied_jitter_y;
  eval.InRenderSubrectDimensions = {render_size.width, render_size.height};  // 3.2.2
  eval.InReset = (reset ? 1 : 0);
  // 3.6.1/3.6.3: the vectors are uv-unit prev - cur relative to the R rectangle; DLSS wants render pixels with "current + MV = previous", so scale by R.
  eval.InMVScaleX = static_cast<float>(render_size.width);
  eval.InMVScaleY = static_cast<float>(render_size.height);
  eval.InPreExposure = 1.f;  // 3.9.2: no pre-exposure
  eval.InExposureScale = 1.f;

  // NGX preserves the immediate context (5.2.5); the render targets are unbound first because the depth resource is bound as RTV0 here and DLSS
  // reads it, and everything else is put back natively afterwards.
  std::array<ID3D11RenderTargetView*, D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT> render_targets = {};
  ID3D11DepthStencilView* depth_stencil_view = nullptr;
  context->OMGetRenderTargets(static_cast<UINT>(render_targets.size()), render_targets.data(), &depth_stencil_view);
  UINT viewport_count = D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE;
  std::array<D3D11_VIEWPORT, D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE> viewports = {};
  context->RSGetViewports(&viewport_count, viewports.data());
  UINT scissor_count = D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE;
  std::array<D3D11_RECT, D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE> scissors = {};
  context->RSGetScissorRects(&scissor_count, scissors.data());
  ID3D11BlendState* blend_state = nullptr;
  std::array<FLOAT, 4> blend_factor = {};
  UINT sample_mask = 0;
  ID3D11DepthStencilState* depth_stencil_state = nullptr;
  UINT stencil_ref = 0;
  ID3D11RasterizerState* rasterizer_state = nullptr;
  context->OMGetBlendState(&blend_state, blend_factor.data(), &sample_mask);
  context->OMGetDepthStencilState(&depth_stencil_state, &stencil_ref);
  context->RSGetState(&rasterizer_state);
  context->OMSetRenderTargets(0, nullptr, nullptr);

  const NVSDK_NGX_Result result = NGX_D3D11_EVALUATE_DLSS_EXT(context, dlss.feature, dlss.params, &eval);

  context->OMSetRenderTargets(static_cast<UINT>(render_targets.size()), render_targets.data(), depth_stencil_view);
  context->RSSetViewports(viewport_count, viewports.data());
  context->RSSetScissorRects(scissor_count, scissors.data());
  context->OMSetBlendState(blend_state, blend_factor.data(), sample_mask);
  context->OMSetDepthStencilState(depth_stencil_state, stencil_ref);
  context->RSSetState(rasterizer_state);
  for (ID3D11RenderTargetView* view : render_targets) {
    if (view != nullptr) view->Release();
  }
  if (depth_stencil_view != nullptr) depth_stencil_view->Release();
  if (blend_state != nullptr) blend_state->Release();
  if (depth_stencil_state != nullptr) depth_stencil_state->Release();
  if (rasterizer_state != nullptr) rasterizer_state->Release();

  if (!std::exchange(dlss.first_eval_logged, true) || NVSDK_NGX_FAILED(result)) {
    Log(NVSDK_NGX_FAILED(result) ? reshade::log::level::warning : reshade::log::level::info,
        std::format("DLSS evaluate (frame {}): {} (color/depth subrect {}x{} of {}x{}, jitter ({:.3f}, {:.3f}), MV scale ({}, {}), reset {})", render.frame, NgxResultText(result),
                    render_size.width, render_size.height, screen.width, screen.height, eval.InJitterOffsetX, eval.InJitterOffsetY, eval.InMVScaleX, eval.InMVScaleY, reset));
  }
  if (NVSDK_NGX_FAILED(result)) {
    if (++dlss.consecutive_failures >= MAX_CONSECUTIVE_EVAL_FAILURES) {
      MarkDlssUnavailable(std::format("DLSS evaluation failed {} frames in a row: {}", dlss.consecutive_failures, NgxResultText(result)));
    }
    return false;
  }
  dlss.consecutive_failures = 0;
  dlss.fresh_feature = false;
  dlss.last_eval_frame = render.frame;
  cmd_list->copy_resource(dlss.output, color_resource);
  return true;
}

// 5.5 / 5.6: release the feature and the parameter maps, then shut NGX down for this device.
inline void OnDlssDestroyDevice(reshade::api::device* device) {
  using namespace internal;
  if (dlss.device != device) return;
  ReleaseDlssFeature();
  if (dlss.params != nullptr) NVSDK_NGX_D3D11_DestroyParameters(dlss.params);
  if (dlss.capability != nullptr) NVSDK_NGX_D3D11_DestroyParameters(dlss.capability);
  if (dlss.ngx_initialized) {
    const NVSDK_NGX_Result result = NVSDK_NGX_D3D11_Shutdown1(dlss.native_device);
    Log(reshade::log::level::info, std::format("NGX shutdown: {}", NgxResultText(result)));
  }
  dlss = {};
  dlss_unavailable.store(false);
}

}  // namespace deadrising_upscale
