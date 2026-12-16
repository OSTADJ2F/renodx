/*
 * Copyright (C) 2026 Carlos Lopez
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include <windows.h>

#include <d3d11.h>

#include <include/reshade.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <format>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "./mv_capture.hpp"
#include "./mv_fill.hpp"
#include "./upscale_patch.hpp"

// AMD FidelityFX FSR 2.2.1 (vendored under fsr2/, see fsr2/README.md). The CMake build compiles only addon.cpp per game, so the vendored
// translation units are included here and become part of the addon's one translation unit.
// The DX11 backend names its resources with WKPDID_D3DDebugObjectNameW; CMake cannot be edited from a game folder, so the import library is requested here.
#pragma comment(lib, "dxguid.lib")

// The order matters: ffx_fsr2_dx11.cpp #defines FSR2_MAX_QUEUED_FRAMES, which ffx_fsr2.cpp declares as a variable.
#include "./fsr2/ffx_assert.cpp"
#include "./fsr2/ffx_fsr2.cpp"
#include "./fsr2/dx11/shaders/ffx_fsr2_shaders_dx11.cpp"
#include "./fsr2/dx11/ffx_fsr2_dx11.cpp"

// FSR 2.2.1 (D3D11 backend) for the render-size scene. Follows AMD's FSR2_v2.2.1 README ("the guide"): quick start checklist (backend interface,
// context create, dispatch, destroy), input resources, motion vectors, camera jitter, camera jump cuts, mipmap biasing, frame time delta, HDR.
// Everything runs on the render thread. The scene sits in the top-left R rectangle of screen-size targets; FSR reads its inputs with integer
// loads at render-size coordinates, so dispatching renderSize = R on the screen-size resources reads exactly that rectangle.
namespace deadrising_upscale {

namespace internal {

constexpr auto FSR2_OUTPUT_FORMAT = reshade::api::format::r16g16b16a16_float;
constexpr uint32_t FSR2_MAX_CONSECUTIVE_FAILURES = 5;
constexpr size_t FSR2_MAX_MESSAGES_LOGGED = 32;
constexpr float FSR2_FALLBACK_FRAME_MS = 16.6f;  // guide "Frame Time Delta Input": ~16.6 ms at 60 fps
constexpr float FSR2_MAX_FRAME_MS = 1000.f;
// No scene camera yet (or an unusable one): the Dead Rising scene projection measured by the motion vector capture (near ~16, far ~4e5, depth standard
// and finite) and a 60 degree vertical field of view, which is not measured. The depth to view space conversion only needs the right order of magnitude.
constexpr float FSR2_FALLBACK_NEAR = 16.f;
constexpr float FSR2_FALLBACK_FAR = 400000.f;
constexpr float FSR2_FALLBACK_FOV_Y = 1.0471976f;
constexpr float FSR2_MIN_FOV_Y = 0.1f;
constexpr float FSR2_MAX_FOV_Y = 3.0f;
constexpr uint32_t FSR2_MIN_TARGET = 64;

struct Fsr2State {
  reshade::api::device* device = nullptr;
  ID3D11Device* native_device = nullptr;
  bool probed = false;
  bool available = false;
  std::string reason = "not initialized yet";
  std::unique_ptr<FfxFsr2Context> context;  // 66 KB: heap allocated
  std::vector<uint64_t> scratch;            // backend scratch memory, must outlive the context
  RenderSize created_screen;
  reshade::api::resource output;
  uint64_t last_eval_frame = 0;
  bool fresh_context = false;
  uint32_t consecutive_failures = 0;
  bool first_eval_logged = false;
  bool no_mv_logged = false;
  std::chrono::steady_clock::time_point last_dispatch_time;
  bool has_last_dispatch_time = false;
};
inline Fsr2State fsr2;
inline std::set<std::wstring> fsr2_messages_seen;

inline void MarkFsr2Unavailable(std::string reason) {
  fsr2.available = false;
  fsr2.reason = std::move(reason);
  fsr2_unavailable.store(true);
  Log(reshade::log::level::warning, std::format("FSR 2.2.1 unavailable: {}", fsr2.reason));
}

// Runtime messages from the guide's debug checker (FFX_FSR2_ENABLE_DEBUG_CHECKING): each distinct message is logged once.
inline void Fsr2Message(FfxFsr2MsgType type, const wchar_t* message) {
  if (message == nullptr || fsr2_messages_seen.size() >= FSR2_MAX_MESSAGES_LOGGED || !fsr2_messages_seen.insert(message).second) return;
  std::string narrow(message, message + std::wcslen(message));
  Log((type == FFX_FSR2_MESSAGE_TYPE_ERROR ? reshade::log::level::error : reshade::log::level::warning), std::format("FSR 2.2.1 {}: {}", (type == FFX_FSR2_MESSAGE_TYPE_ERROR ? "error" : "warning"), narrow));
}

inline std::string Fsr2ErrorText(FfxErrorCode code) {
  return std::format("FfxErrorCode {:#010x}", static_cast<uint32_t>(code));
}

// Guide "Quick start checklist" step 11 and "Memory management": destroy the context (the GPU is assumed idle; D3D11 refcounts what is in flight) and
// the output texture. Logged so live switching shows the lifetime.
inline void DestroyFsr2Context(const char* why) {
  if (fsr2.context == nullptr && fsr2.output.handle == 0) return;
  if (fsr2.context != nullptr) {
    const FfxErrorCode result = ffxFsr2ContextDestroy(fsr2.context.get());
    Log(reshade::log::level::info, std::format("FSR 2.2.1 context destroyed ({}): {}", why, (result == FFX_OK ? "ok" : Fsr2ErrorText(result))));
    fsr2.context.reset();
  }
  if (fsr2.output.handle != 0) {
    fsr2.device->destroy_resource(fsr2.output);
    fsr2.output = {0};
  }
  fsr2.created_screen = {};
}

// Quick start steps 8 and 9: backend interface (scratch buffer sized by ffxFsr2GetScratchMemorySizeDX11), then ffxFsr2ContextCreate.
inline bool CreateFsr2Context(const RenderSize& screen) {
  DestroyFsr2Context("recreate");
  if (screen.width < FSR2_MIN_TARGET || screen.height < FSR2_MIN_TARGET) {
    MarkFsr2Unavailable(std::format("target {}x{} is below the supported minimum {}x{}", screen.width, screen.height, FSR2_MIN_TARGET, FSR2_MIN_TARGET));
    return false;
  }
  // Flags (guide "Input resources", "Depth buffer configurations", "Providing motion vectors", "Exposure", "HDR support"):
  // HIGH_DYNAMIC_RANGE: the scene color is linear HDR. Motion vectors are at render resolution, so no DISPLAY_RESOLUTION_MOTION_VECTORS, and they carry no
  // jitter (they come from the matrices; jitter is a viewport shift), so no MOTION_VECTORS_JITTER_CANCELLATION. Depth is standard [0..1] with a finite
  // far plane: no DEPTH_INVERTED, no DEPTH_INFINITE. No exposure texture exists: AUTO_EXPOSURE. DEBUG_CHECKING (development only) is off in shipped builds.
  const uint32_t flags = FFX_FSR2_ENABLE_HIGH_DYNAMIC_RANGE | FFX_FSR2_ENABLE_AUTO_EXPOSURE;

  fsr2.scratch.assign((ffxFsr2GetScratchMemorySizeDX11() + sizeof(uint64_t) - 1) / sizeof(uint64_t), 0);
  fsr2.context = std::make_unique<FfxFsr2Context>();
  FfxFsr2ContextDescription description = {};
  FfxErrorCode result = ffxFsr2GetInterfaceDX11(&description.callbacks, fsr2.native_device, fsr2.scratch.data(), fsr2.scratch.size() * sizeof(uint64_t));
  if (result == FFX_OK) {
    description.flags = flags;
    description.maxRenderSize = {screen.width, screen.height};  // the ratio changes R, never above the screen size: no context recreation for it
    description.displaySize = {screen.width, screen.height};
    description.device = ffxGetDeviceDX11(fsr2.native_device);
    description.fpMessage = Fsr2Message;
    try {
      result = ffxFsr2ContextCreate(fsr2.context.get(), &description);
    } catch (...) {
      result = FFX_ERROR_BACKEND_API_ERROR;  // the DX11 backend throws on a failed D3D11 call
    }
  }
  Log((result == FFX_OK ? reshade::log::level::info : reshade::log::level::warning),
      std::format("FSR 2.2.1 context create: max render {}x{}, display {}x{}, flags {:#x} (HDR|AUTO_EXPOSURE; low-res non-jittered motion vectors, standard finite depth): {}", screen.width,
                  screen.height, screen.width, screen.height, flags, (result == FFX_OK ? "ok" : Fsr2ErrorText(result))));
  if (result != FFX_OK) {
    fsr2.context.reset();
    MarkFsr2Unavailable(std::format("context creation failed ({})", Fsr2ErrorText(result)));
    return false;
  }

  // Output: screen-size UAV texture, copied into the scene color target after the dispatch.
  const bool output_created = fsr2.device->create_resource(
      reshade::api::resource_desc(screen.width, screen.height, 1, 1, FSR2_OUTPUT_FORMAT, 1, reshade::api::memory_heap::gpu_only,
                                  reshade::api::resource_usage::unordered_access | reshade::api::resource_usage::shader_resource | reshade::api::resource_usage::copy_source),
      nullptr, reshade::api::resource_usage::shader_resource, &fsr2.output);
  if (!output_created) {
    DestroyFsr2Context("output texture creation failed");
    MarkFsr2Unavailable("output texture creation failed");
    return false;
  }
  fsr2.created_screen = screen;
  fsr2.fresh_context = true;
  fsr2.has_last_dispatch_time = false;
  const RenderSize render = CurrentRenderSize();
  // Guide "Mipmap biasing": mipBias = log2(render / display) - 1.0 (-1.58 at 1.5x, -2.0 at 2.0x). Applied to the material samplers at bind time by upscale_mip_bias.hpp.
  Log(reshade::log::level::info, std::format("FSR 2.2.1 recommended material mip bias {:.3f} (log2({}/{}) - 1); applied at sampler bind time, phase count {}", std::log2(static_cast<float>(render.width) / static_cast<float>(screen.width)) - 1.f,
                                           render.width, screen.width, ffxFsr2GetJitterPhaseCount(static_cast<int32_t>(render.width), static_cast<int32_t>(screen.width))));
  return true;
}

// Scene camera for the dispatch (guide "Input resources" / dispatch description: cameraNear, cameraFar, cameraFovAngleVertical). Near and far come from the
// current view-projection the motion vector capture holds, the vertical FOV from its y row (|row_y.xyz| = 1 / tan(fov / 2) for unit view axes); an
// unusable camera falls back to the FSR2_FALLBACK_* constants above. Depth is standard, so cameraNear < cameraFar.
struct SceneCamera {
  float near_plane = FSR2_FALLBACK_NEAR;
  float far_plane = FSR2_FALLBACK_FAR;
  float fov_y = FSR2_FALLBACK_FOV_Y;
  bool from_camera = false;
};

inline SceneCamera CurrentSceneCamera() {
  SceneCamera camera;
  const float* view_proj = deadrising_mv::CurViewProj();
  if (view_proj == nullptr) return camera;
  std::array<float, 16> matrix = {};
  std::copy_n(view_proj, matrix.size(), matrix.begin());
  float near_plane = 0.f;
  float far_plane = 0.f;
  deadrising_mv::internal::CameraDepthRange(matrix, &near_plane, &far_plane);
  const float y_scale = std::sqrt(matrix[4] * matrix[4] + matrix[5] * matrix[5] + matrix[6] * matrix[6]);
  const float fov_y = 2.f * std::atan(1.f / y_scale);
  if (std::isfinite(near_plane) && std::isfinite(far_plane) && near_plane > 0.f && far_plane > near_plane && std::isfinite(fov_y) && fov_y > FSR2_MIN_FOV_Y && fov_y < FSR2_MAX_FOV_Y) {
    camera = {.near_plane = near_plane, .far_plane = far_plane, .fov_y = fov_y, .from_camera = true};
  }
  return camera;
}

// The compute state FSR2's D3D11 backend overwrites (it unbinds what it binds, but not what was bound before) plus the render targets, which are
// unbound for the dispatch because the depth resource is bound as RTV0 at the depth resolve while FSR2 reads it as an SRV.
struct NativeStateScope {
  static constexpr UINT SRV_SLOTS = 32;
  static constexpr UINT UAV_SLOTS = D3D11_PS_CS_UAV_REGISTER_COUNT;
  static constexpr UINT CB_SLOTS = 4;
  static constexpr UINT SAMPLER_SLOTS = 2;

  ID3D11DeviceContext* context;
  std::array<ID3D11RenderTargetView*, D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT> render_targets = {};
  ID3D11DepthStencilView* depth_stencil_view = nullptr;
  ID3D11ComputeShader* shader = nullptr;
  std::array<ID3D11ShaderResourceView*, SRV_SLOTS> srvs = {};
  std::array<ID3D11UnorderedAccessView*, UAV_SLOTS> uavs = {};
  std::array<ID3D11Buffer*, CB_SLOTS> constant_buffers = {};
  std::array<ID3D11SamplerState*, SAMPLER_SLOTS> samplers = {};

  explicit NativeStateScope(ID3D11DeviceContext* native_context) : context(native_context) {
    context->OMGetRenderTargets(static_cast<UINT>(render_targets.size()), render_targets.data(), &depth_stencil_view);
    context->CSGetShader(&shader, nullptr, nullptr);
    context->CSGetShaderResources(0, SRV_SLOTS, srvs.data());
    context->CSGetUnorderedAccessViews(0, UAV_SLOTS, uavs.data());
    context->CSGetConstantBuffers(0, CB_SLOTS, constant_buffers.data());
    context->CSGetSamplers(0, SAMPLER_SLOTS, samplers.data());
    context->OMSetRenderTargets(0, nullptr, nullptr);
  }
  NativeStateScope(const NativeStateScope&) = delete;
  NativeStateScope& operator=(const NativeStateScope&) = delete;

  ~NativeStateScope() {
    context->OMSetRenderTargets(static_cast<UINT>(render_targets.size()), render_targets.data(), depth_stencil_view);
    context->CSSetShader(shader, nullptr, 0);
    context->CSSetShaderResources(0, SRV_SLOTS, srvs.data());
    context->CSSetUnorderedAccessViews(0, UAV_SLOTS, uavs.data(), nullptr);
    context->CSSetConstantBuffers(0, CB_SLOTS, constant_buffers.data());
    context->CSSetSamplers(0, SAMPLER_SLOTS, samplers.data());
    const auto release_all = [](auto& views) {
      for (auto* view : views) {
        if (view != nullptr) view->Release();
      }
    };
    release_all(render_targets);
    release_all(srvs);
    release_all(uavs);
    release_all(constant_buffers);
    release_all(samplers);
    if (depth_stencil_view != nullptr) depth_stencil_view->Release();
    if (shader != nullptr) shader->Release();
  }
};

}  // namespace internal

// Probes FSR 2.2.1 once per device: D3D11 with feature level 11_0 or better (the backend's shaders are cs_5_0). No context is created until the first dispatch.
inline void ProbeFsr2(reshade::api::device* device) {
  using namespace internal;
  if (fsr2.probed) return;
  fsr2.probed = true;
  fsr2.device = device;
  if (device->get_api() != reshade::api::device_api::d3d11) {
    MarkFsr2Unavailable("the game is not running on D3D11");
    return;
  }
  fsr2.native_device = reinterpret_cast<ID3D11Device*>(device->get_native());  // ReShade's native handle is the real D3D11 device the backend needs
  const D3D_FEATURE_LEVEL level = fsr2.native_device->GetFeatureLevel();
  if (level < D3D_FEATURE_LEVEL_11_0) {
    MarkFsr2Unavailable(std::format("the D3D11 device has feature level {:#x}, FSR 2.2.1 needs 11_0", static_cast<uint32_t>(level)));
    return;
  }
  fsr2.available = true;
  fsr2.reason.clear();
  Log(reshade::log::level::info, std::format("FSR 2.2.1 available (D3D11 feature level {:#x}, FSR2 API {}.{}.{})", static_cast<uint32_t>(level), FFX_FSR2_VERSION_MAJOR, FFX_FSR2_VERSION_MINOR, FFX_FSR2_VERSION_PATCH));
}

// Reason text is empty while FSR 2.2.1 is usable.
inline bool Fsr2Available(std::string* reason) {
  using namespace internal;
  const bool usable = !fsr2_unavailable.load();
  if (reason != nullptr) *reason = (usable ? std::string() : fsr2.reason);
  return usable;
}

// Dispatches FSR 2.2.1 (guide quick start step 10) from the top-left R rectangle of `color_resource` / `depth_resource` and writes the full screen-size
// result into `color_resource`. Returns false (nothing changed) when FSR cannot run this frame so the caller falls back.
inline bool RunFsr2(reshade::api::command_list* cmd_list, reshade::api::resource color_resource, reshade::api::resource depth_resource) {
  using namespace internal;
  using deadrising_mv::internal::render;
  if (fsr2_unavailable.load()) return false;
  reshade::api::device* device = cmd_list->get_device();
  if (!fsr2.probed) ProbeFsr2(device);
  if (!fsr2.available || fsr2.device != device) return false;

  const reshade::api::resource_view motion_view = deadrising_mv::FinalMvView();
  if (motion_view.handle == 0) {
    if (!std::exchange(fsr2.no_mv_logged, true)) Log(reshade::log::level::warning, "FSR 2.2.1 skipped: the final motion vector texture was not written this frame");
    return false;
  }
  const reshade::api::resource motion_resource = device->get_resource_from_view(motion_view);

  const RenderSize screen = CurrentScreenSize();
  const RenderSize render_size = CurrentRenderSize();
  if (fsr2.context == nullptr || fsr2.created_screen != screen) {
    if (!CreateFsr2Context(screen)) return false;
  }

  // Guide "Camera jump cuts": reset on the first frame after a discontinuity (camera cut from the fill pass), on a new context and after skipped frames.
  const bool reset = deadrising_mv::MvResetThisFrame() || fsr2.fresh_context || fsr2.last_eval_frame + 1 != render.frame;

  // Guide "Frame Time Delta Input": milliseconds since the previous dispatch.
  const auto now = std::chrono::steady_clock::now();
  float frame_ms = FSR2_FALLBACK_FRAME_MS;
  if (fsr2.has_last_dispatch_time) {
    frame_ms = std::clamp(std::chrono::duration<float, std::milli>(now - fsr2.last_dispatch_time).count(), 1.f, FSR2_MAX_FRAME_MS);
  }
  fsr2.last_dispatch_time = now;
  fsr2.has_last_dispatch_time = true;

  const SceneCamera camera = CurrentSceneCamera();
  const float sharpness = std::clamp(upscale_sharpness_value.load(std::memory_order_relaxed), 0.f, 1.f);

  FfxFsr2DispatchDescription dispatch = {};
  auto* native_context = reinterpret_cast<ID3D11DeviceContext*>(cmd_list->get_native());
  dispatch.commandList = native_context;
  dispatch.color = ffxGetResourceDX11(fsr2.context.get(), reinterpret_cast<ID3D11Resource*>(color_resource.handle), L"FSR2_InputColor", FFX_RESOURCE_STATE_COMPUTE_READ);
  dispatch.depth = ffxGetResourceDX11(fsr2.context.get(), reinterpret_cast<ID3D11Resource*>(depth_resource.handle), L"FSR2_InputDepth", FFX_RESOURCE_STATE_COMPUTE_READ);
  dispatch.motionVectors = ffxGetResourceDX11(fsr2.context.get(), reinterpret_cast<ID3D11Resource*>(motion_resource.handle), L"FSR2_InputMotionVectors", FFX_RESOURCE_STATE_COMPUTE_READ);
  dispatch.output = ffxGetResourceDX11(fsr2.context.get(), reinterpret_cast<ID3D11Resource*>(fsr2.output.handle), L"FSR2_Output", FFX_RESOURCE_STATE_UNORDERED_ACCESS);
  dispatch.jitterOffset = {render_state.applied_jitter_x, render_state.applied_jitter_y};  // guide "Camera jitter": the offset applied this frame, in render pixels, +x right, +y down
  // Guide "Providing motion vectors": FSR2 multiplies the vectors by motionVectorScale / renderSize, so (R.w, R.h) keeps our uv-unit prev - cur vectors
  // (previous = current + MV, relative to the R rectangle) as they are, the same scale DLSS gets in pixels.
  dispatch.motionVectorScale = {static_cast<float>(render_size.width), static_cast<float>(render_size.height)};
  dispatch.renderSize = {render_size.width, render_size.height};
  dispatch.enableSharpening = sharpness > 0.f;  // RCAS pass (guide "Robust Contrast Adaptive Sharpening")
  dispatch.sharpness = sharpness;
  dispatch.frameTimeDelta = frame_ms;
  dispatch.preExposure = 1.f;  // no pre-exposure (guide "Exposure"); AUTO_EXPOSURE is set
  dispatch.reset = reset;
  dispatch.cameraNear = camera.near_plane;
  dispatch.cameraFar = camera.far_plane;
  dispatch.cameraFovAngleVertical = camera.fov_y;
  dispatch.viewSpaceToMetersFactor = 0.f;  // unknown scene unit: the backend treats 0 as 1

  FfxErrorCode result = FFX_OK;
  {
    const NativeStateScope state(native_context);
    try {
      result = ffxFsr2ContextDispatch(fsr2.context.get(), &dispatch);
    } catch (...) {
      result = FFX_ERROR_BACKEND_API_ERROR;  // the DX11 backend throws on a failed D3D11 call
    }
  }

  if (!std::exchange(fsr2.first_eval_logged, true) || result != FFX_OK) {
    Log((result == FFX_OK ? reshade::log::level::info : reshade::log::level::warning),
        std::format("FSR 2.2.1 dispatch (frame {}): {} (render {}x{} of {}x{}, jitter ({:.3f}, {:.3f}), MV scale ({}, {}), sharpness {:.2f}, frame {:.2f} ms, reset {}, camera near {:.4g} far {:.4g} fov {:.3f} rad {})",
                    render.frame, (result == FFX_OK ? "ok" : Fsr2ErrorText(result)), render_size.width, render_size.height, screen.width, screen.height, dispatch.jitterOffset.x, dispatch.jitterOffset.y,
                    dispatch.motionVectorScale.x, dispatch.motionVectorScale.y, sharpness, frame_ms, reset, camera.near_plane, camera.far_plane, camera.fov_y, (camera.from_camera ? "from the scene camera" : "fallback constants")));
  }
  if (result != FFX_OK) {
    if (++fsr2.consecutive_failures >= FSR2_MAX_CONSECUTIVE_FAILURES) {
      MarkFsr2Unavailable(std::format("dispatch failed {} frames in a row ({})", fsr2.consecutive_failures, Fsr2ErrorText(result)));
    }
    return false;
  }
  fsr2.consecutive_failures = 0;
  fsr2.fresh_context = false;
  fsr2.last_eval_frame = render.frame;
  cmd_list->copy_resource(fsr2.output, color_resource);
  return true;
}

// Quick start step 11 on device destruction.
inline void OnFsr2DestroyDevice(reshade::api::device* device) {
  using namespace internal;
  if (fsr2.device != device) return;
  DestroyFsr2Context("device destroyed");
  fsr2 = {};
  fsr2_unavailable.store(false);
}

}  // namespace deadrising_upscale
