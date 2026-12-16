/*
 * Copyright (C) 2026 Carlos Lopez
 * SPDX-License-Identifier: MIT
 */

// DLAA for the Telltale Tool D3D11 titles (Batman S1/S2) on NVIDIA NGX, through RenoDX's D3D11Reconstruction (utils/dlss/nvngx_host.hpp), fed with
// the mod's own motion vectors (motion_vectors.hpp).
//
// On when the DLAA setting (features::dlaa) or the dev switch (dlaa_switch.hpp) says so, live: the NGX instance and the DLSS feature are created
// on the first frame that uses them and released with the device. The motion vector system runs whenever DLAA is available (Batman and
// nvngx_dlss.dll next to the exe), so no restart is needed to turn it on.
//
// Per frame, just before the bloom prefilter draw (pixel shader 0x82CC606A, the end of the scene draws): the scene colour (that draw's linear
// float input), the scene depth (motion_vectors::GetSceneDepth, converted to R32_FLOAT) and the vectors of motion_vectors.hpp (Fill() first) go to
// DLSS in DLAA mode, the result is copied back over the scene colour (through the RCAS pass when Sharpness > 0), and the game's SMAA is cancelled
// for the rest of the frame (the edge and weight passes skipped, the blend drawn as a copy so the UI phase start still happens).
//
// Conventions (to be proven in game with the dev flips of dlaa_switch.hpp):
//   - Motion vectors: R16G16_FLOAT, UV space (fraction of the screen, Y down), previous position minus current, unjittered, camera motion
//     included; NGX scales them to pixels with {width, height}.
//   - Jitter: the sub pixel offset motion_vectors.hpp shifted the scene viewports by, in pixels in [-0.5, 0.5], X right and Y down, passed unchanged.
//   - Depth: reversed Z (DepthInverted), HDR colour, auto exposure.
//
// Wiring in DllMain: telltale::dlaa::Use(fdw_reason) after telltale::ui::Use and telltale::motion_vectors::Use (registering after the UI mod's
// callbacks keeps the UI phase start of the SMAA blend draw ahead of the copy).
//
// Game folder addition: nvngx_dlss.dll next to the exe.

#pragma once

#include <d3d11_1.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <exception>
#include <format>
#include <optional>
#include <string>

#include <embed/shaders.h>
#include <include/reshade.hpp>
#include <nvsdk_ngx.h>

#include "../../utils/command_action.hpp"
#include "../../utils/dlss/d3d11.hpp"
#include "../../utils/dlss/nvngx_host.hpp"
#include "../../utils/path.hpp"
#include "./dlaa_switch.hpp"
#include "./features.hpp"
#include "./motion_vectors.hpp"
#include "./title.hpp"

namespace telltale::dlaa {

namespace internal {

using Microsoft::WRL::ComPtr;
namespace command_action = renodx::utils::command_action;
namespace nvngx_host = renodx::utils::dlss::nvngx_host;

static constexpr const char* LOG_PREFIX = "telltale: dlaa: ";
static constexpr const char* PROJECT_ID = "7e0a6f24-3c1d-4b58-9a2e-5d81c4f7b3a6";
static constexpr const char* ENGINE_VERSION = "Telltale Tool";
static constexpr uint32_t BLOOM_PREFILTER_HASH = 0x82CC606Au;
// Luma 1 Batman: the SMAA edge detection and blend weight passes are skipped while DLAA runs; the neighborhood blend (it also
// starts the UI phase in ui.hpp) becomes a copy of its input.
static constexpr uint32_t SMAA_EDGE_HASH = 0x66C5E5A2u;
static constexpr uint32_t SMAA_WEIGHT_HASH = 0x0D7BC861u;
static constexpr uint32_t SMAA_BLEND_HASH = 0xA2F34C2Eu;
static constexpr uint32_t JITTER_PHASES = 8u;
static constexpr uint32_t SCENE_SLOT_SCAN_COUNT = 8u;
// RCAS strength is exp2(-stops), stops = 2 * (1 - sharpness): the setting's 1 is the sharpest, 0 turns the pass off.
static constexpr float RCAS_MAX_STOPS = 2.f;
static constexpr float RCAS_MIN_SHARPNESS = 0.001f;
static constexpr int32_t FEATURE_FLAGS = NVSDK_NGX_DLSS_Feature_Flags_IsHDR | NVSDK_NGX_DLSS_Feature_Flags_DepthInverted
                                         | NVSDK_NGX_DLSS_Feature_Flags_AutoExposure;

enum class Event : uint8_t {
  ARMED,
  NGX_INIT,
  SCENE_INPUT,
  FEATURE_CREATED,
  FIRST_EVALUATE,
  FIRST_COPY_BACK,
  SMAA_BYPASSED,
  SMAA_COPY_UNAVAILABLE,
  RCAS_APPLIED,
  RCAS_UNAVAILABLE,
  MV_RESET,
  MV_INACTIVE,
  MV_NOT_READY,
  MV_FORMAT,
  MV_FILL,
  DEPTH_NOT_READY,
  DEPTH_FORMAT,
  NO_SCENE_COLOR,
  SCENE_FORMAT,
  RESOURCES,
  SNAPSHOT,
  EVALUATE,
  EXCEPTION,
  COUNT,
};
static std::array<std::atomic_bool, static_cast<size_t>(Event::COUNT)> logged = {};

inline void LogOnce(Event event, reshade::log::level level, const std::string& message) {
  if (logged[static_cast<size_t>(event)].exchange(true)) return;
  reshade::log::message(level, (std::string(LOG_PREFIX) + message).c_str());
}

inline void LogInfo(Event event, const std::string& message) {
  LogOnce(event, reshade::log::level::info, message);
}

inline void LogFailure(Event event, const std::string& reason) {
  LogOnce(event, reshade::log::level::warning, "FAILED: " + reason);
}

// Textures and shaders owned by the mod, rebuilt when the scene size or format changes.
struct Resources {
  uint32_t width = 0u;
  uint32_t height = 0u;
  DXGI_FORMAT color_format = DXGI_FORMAT_UNKNOWN;
  DXGI_FORMAT depth_copy_format = DXGI_FORMAT_UNKNOWN;
  // The scene colour copy DLSS reads and writes in place (typed float, so a typeless scene colour needs no special views).
  ComPtr<ID3D11Texture2D> color;
  D3D11_TEXTURE2D_DESC color_desc = {};
  // The scene depth copy (any depth format, viewable) and its R32_FLOAT conversion that DLSS reads.
  ComPtr<ID3D11Texture2D> depth_copy;
  ComPtr<ID3D11ShaderResourceView> depth_copy_view;
  ComPtr<ID3D11Texture2D> depth;
  ComPtr<ID3D11UnorderedAccessView> depth_uav;
  ComPtr<ID3D11ComputeShader> depth_shader;
  // RCAS: reads the DLAA result, writes its own texture that is copied back into the scene colour. Without them (creation failed) the DLAA result is
  // copied back unsharpened.
  ComPtr<ID3D11ComputeShader> rcas_shader;
  ComPtr<ID3D11Buffer> rcas_constants;
  ComPtr<ID3D11ShaderResourceView> rcas_source_view;
  ComPtr<ID3D11Texture2D> rcas_texture;
  ComPtr<ID3D11UnorderedAccessView> rcas_view;
};

static Resources resources;
static nvngx_host::D3D11Reconstruction reconstruction;
static bool registered = false;
static bool disabled = false;
// The jitter request last sent to the motion vector system (it is asked for only while DLAA runs).
static bool jitter_requested = false;
// The present counter (frames start at one).
static uint64_t frame_index = 1u;
// The last frame DLAA replaced the scene colour for (the SMAA bypass of that frame follows it); zero before the first.
static uint64_t applied_frame = 0u;
// The last frame DLSS ran for; zero when the previous frame was skipped.
static uint64_t previous_frame = 0u;
static int32_t logged_preset = -1;

class PredicationGuard {
 public:
  explicit PredicationGuard(ID3D11DeviceContext* context) : context(context) {
    context->GetPredication(&predicate, &value);
    context->SetPredication(nullptr, FALSE);
  }
  PredicationGuard(const PredicationGuard&) = delete;
  PredicationGuard& operator=(const PredicationGuard&) = delete;
  ~PredicationGuard() { context->SetPredication(predicate.Get(), value); }

 private:
  ID3D11DeviceContext* context;
  ComPtr<ID3D11Predicate> predicate;
  BOOL value = FALSE;
};

// Restores the render targets and depth stencil: motion_vectors::Fill() unbinds them.
class OutputMergerGuard {
 public:
  explicit OutputMergerGuard(ID3D11DeviceContext* context) : context(context) {
    context->OMGetRenderTargets(static_cast<UINT>(views.size()), views.data(), &depth_stencil);
  }
  OutputMergerGuard(const OutputMergerGuard&) = delete;
  OutputMergerGuard& operator=(const OutputMergerGuard&) = delete;
  ~OutputMergerGuard() {
    context->OMSetRenderTargets(static_cast<UINT>(views.size()), views.data(), depth_stencil);
    for (auto* view : views) {
      if (view != nullptr) view->Release();
    }
    if (depth_stencil != nullptr) depth_stencil->Release();
  }

 private:
  ID3D11DeviceContext* context;
  std::array<ID3D11RenderTargetView*, D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT> views = {};
  ID3D11DepthStencilView* depth_stencil = nullptr;
};

// Restores the pipeline state the draw had with native calls: NGX evaluates on the immediate context and leaves its own state bound.
// Native Get* returns what is really bound (including RenoDX's resource view clones), which an API-level replay would not.
class StateGuard {
 public:
  explicit StateGuard(ID3D11DeviceContext* context) : context(context) {
    context->OMGetBlendState(&blend_state, blend_factor.data(), &sample_mask);
    context->OMGetDepthStencilState(&depth_stencil_state, &stencil_ref);
    context->RSGetState(&rasterizer_state);
    context->RSGetViewports(&viewport_count, nullptr);
    context->RSGetViewports(&viewport_count, viewports.data());
    context->RSGetScissorRects(&scissor_count, nullptr);
    context->RSGetScissorRects(&scissor_count, scissors.data());

    vs_instance_count = static_cast<UINT>(vs_instances.size());
    ps_instance_count = static_cast<UINT>(ps_instances.size());
    cs_instance_count = static_cast<UINT>(cs_instances.size());
    context->VSGetShader(&vs, vs_instances.data(), &vs_instance_count);
    context->PSGetShader(&ps, ps_instances.data(), &ps_instance_count);
    context->CSGetShader(&cs, cs_instances.data(), &cs_instance_count);
    context->VSGetConstantBuffers(0u, static_cast<UINT>(vs_buffers.size()), vs_buffers.data());
    context->PSGetConstantBuffers(0u, static_cast<UINT>(ps_buffers.size()), ps_buffers.data());
    context->CSGetConstantBuffers(0u, static_cast<UINT>(cs_buffers.size()), cs_buffers.data());
    context->VSGetShaderResources(0u, static_cast<UINT>(vs_views.size()), vs_views.data());
    context->PSGetShaderResources(0u, static_cast<UINT>(ps_views.size()), ps_views.data());
    context->CSGetShaderResources(0u, static_cast<UINT>(cs_views.size()), cs_views.data());
    context->VSGetSamplers(0u, static_cast<UINT>(vs_samplers.size()), vs_samplers.data());
    context->PSGetSamplers(0u, static_cast<UINT>(ps_samplers.size()), ps_samplers.data());
    context->CSGetSamplers(0u, static_cast<UINT>(cs_samplers.size()), cs_samplers.data());
    context->CSGetUnorderedAccessViews(0u, static_cast<UINT>(uavs.size()), uavs.data());

    context->IAGetInputLayout(&input_layout);
    context->IAGetPrimitiveTopology(&topology);
    context->IAGetVertexBuffers(0u, 1u, &vertex_buffer, &vertex_stride, &vertex_offset);
    context->IAGetIndexBuffer(&index_buffer, &index_format, &index_offset);
  }
  StateGuard(const StateGuard&) = delete;
  StateGuard& operator=(const StateGuard&) = delete;
  ~StateGuard() {
    context->OMSetBlendState(blend_state, blend_factor.data(), sample_mask);
    context->OMSetDepthStencilState(depth_stencil_state, stencil_ref);
    context->RSSetState(rasterizer_state);
    context->RSSetViewports(viewport_count, viewports.data());
    context->RSSetScissorRects(scissor_count, scissors.data());

    context->VSSetShader(vs, vs_instances.data(), vs_instance_count);
    context->PSSetShader(ps, ps_instances.data(), ps_instance_count);
    context->CSSetShader(cs, cs_instances.data(), cs_instance_count);
    context->VSSetConstantBuffers(0u, static_cast<UINT>(vs_buffers.size()), vs_buffers.data());
    context->PSSetConstantBuffers(0u, static_cast<UINT>(ps_buffers.size()), ps_buffers.data());
    context->CSSetConstantBuffers(0u, static_cast<UINT>(cs_buffers.size()), cs_buffers.data());
    context->VSSetShaderResources(0u, static_cast<UINT>(vs_views.size()), vs_views.data());
    context->PSSetShaderResources(0u, static_cast<UINT>(ps_views.size()), ps_views.data());
    context->CSSetShaderResources(0u, static_cast<UINT>(cs_views.size()), cs_views.data());
    context->VSSetSamplers(0u, static_cast<UINT>(vs_samplers.size()), vs_samplers.data());
    context->PSSetSamplers(0u, static_cast<UINT>(ps_samplers.size()), ps_samplers.data());
    context->CSSetSamplers(0u, static_cast<UINT>(cs_samplers.size()), cs_samplers.data());
    const std::array<UINT, D3D11_1_UAV_SLOT_COUNT> keep_counts = [] {
      std::array<UINT, D3D11_1_UAV_SLOT_COUNT> counts = {};
      counts.fill(0xFFFFFFFFu);
      return counts;
    }();
    context->CSSetUnorderedAccessViews(0u, static_cast<UINT>(uavs.size()), uavs.data(), keep_counts.data());

    context->IASetInputLayout(input_layout);
    context->IASetPrimitiveTopology(topology);
    context->IASetVertexBuffers(0u, 1u, &vertex_buffer, &vertex_stride, &vertex_offset);
    context->IASetIndexBuffer(index_buffer, index_format, index_offset);

    ReleaseAll(blend_state, depth_stencil_state, rasterizer_state, vs, ps, cs, input_layout, vertex_buffer, index_buffer);
    ReleaseAll(vs_instances, vs_instance_count);
    ReleaseAll(ps_instances, ps_instance_count);
    ReleaseAll(cs_instances, cs_instance_count);
    for (auto* object : vs_buffers) ReleaseAll(object);
    for (auto* object : ps_buffers) ReleaseAll(object);
    for (auto* object : cs_buffers) ReleaseAll(object);
    for (auto* object : vs_views) ReleaseAll(object);
    for (auto* object : ps_views) ReleaseAll(object);
    for (auto* object : cs_views) ReleaseAll(object);
    for (auto* object : vs_samplers) ReleaseAll(object);
    for (auto* object : ps_samplers) ReleaseAll(object);
    for (auto* object : cs_samplers) ReleaseAll(object);
    for (auto* object : uavs) ReleaseAll(object);
  }

 private:
  template <typename... T>
  static void ReleaseAll(T*... objects) {
    ((objects != nullptr ? static_cast<void>(objects->Release()) : void()), ...);
  }
  template <size_t N>
  static void ReleaseAll(const std::array<ID3D11ClassInstance*, N>& instances, UINT count) {
    for (UINT i = 0u; i < count; ++i) ReleaseAll(instances[i]);
  }

  ID3D11DeviceContext* context;
  ID3D11BlendState* blend_state = nullptr;
  std::array<FLOAT, 4> blend_factor = {};
  UINT sample_mask = 0u;
  ID3D11DepthStencilState* depth_stencil_state = nullptr;
  UINT stencil_ref = 0u;
  ID3D11RasterizerState* rasterizer_state = nullptr;
  UINT viewport_count = D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE;
  std::array<D3D11_VIEWPORT, D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE> viewports = {};
  UINT scissor_count = D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE;
  std::array<D3D11_RECT, D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE> scissors = {};

  ID3D11VertexShader* vs = nullptr;
  ID3D11PixelShader* ps = nullptr;
  ID3D11ComputeShader* cs = nullptr;
  std::array<ID3D11ClassInstance*, 256> vs_instances = {};
  std::array<ID3D11ClassInstance*, 256> ps_instances = {};
  std::array<ID3D11ClassInstance*, 256> cs_instances = {};
  UINT vs_instance_count = 0u;
  UINT ps_instance_count = 0u;
  UINT cs_instance_count = 0u;
  std::array<ID3D11Buffer*, D3D11_COMMONSHADER_CONSTANT_BUFFER_API_SLOT_COUNT> vs_buffers = {};
  std::array<ID3D11Buffer*, D3D11_COMMONSHADER_CONSTANT_BUFFER_API_SLOT_COUNT> ps_buffers = {};
  std::array<ID3D11Buffer*, D3D11_COMMONSHADER_CONSTANT_BUFFER_API_SLOT_COUNT> cs_buffers = {};
  std::array<ID3D11ShaderResourceView*, D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT> vs_views = {};
  std::array<ID3D11ShaderResourceView*, D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT> ps_views = {};
  std::array<ID3D11ShaderResourceView*, D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT> cs_views = {};
  std::array<ID3D11SamplerState*, D3D11_COMMONSHADER_SAMPLER_SLOT_COUNT> vs_samplers = {};
  std::array<ID3D11SamplerState*, D3D11_COMMONSHADER_SAMPLER_SLOT_COUNT> ps_samplers = {};
  std::array<ID3D11SamplerState*, D3D11_COMMONSHADER_SAMPLER_SLOT_COUNT> cs_samplers = {};
  std::array<ID3D11UnorderedAccessView*, D3D11_1_UAV_SLOT_COUNT> uavs = {};

  ID3D11InputLayout* input_layout = nullptr;
  D3D11_PRIMITIVE_TOPOLOGY topology = D3D11_PRIMITIVE_TOPOLOGY_UNDEFINED;
  ID3D11Buffer* vertex_buffer = nullptr;
  UINT vertex_stride = 0u;
  UINT vertex_offset = 0u;
  ID3D11Buffer* index_buffer = nullptr;
  DXGI_FORMAT index_format = DXGI_FORMAT_UNKNOWN;
  UINT index_offset = 0u;
};

inline bool IsImmediateContext(reshade::api::command_list* commands) {
  auto* context = reinterpret_cast<ID3D11DeviceContext*>(static_cast<uintptr_t>(commands->get_native()));
  return context->GetType() == D3D11_DEVICE_CONTEXT_IMMEDIATE;
}

// DLAA owns the jitter request: on while it runs, off otherwise (the scene is then drawn unshifted).
inline void SetJitter(bool enabled) {
  if (jitter_requested == enabled) return;
  jitter_requested = enabled;
  motion_vectors::SetJitterPhases(enabled ? JITTER_PHASES : 0u);
}

// GPU timing of the DLAA work (timestamp queries on the immediate context, a ring of four sets read three frames late without blocking).
class GpuTimer {
 public:
  static constexpr size_t RING = 4u;
  static constexpr uint32_t LOG_FRAMES = 1200u;

  // Opens the disjoint query and stamps T0 (call right before the NGX evaluate). Returns false when queries are unavailable.
  bool Begin(ID3D11DeviceContext* context, int32_t preset, uint32_t width, uint32_t height) {
    active = nullptr;
    if (failed) return false;
    Slot& slot = slots[counter % RING];
    slot.pending = false;
    if (slot.disjoint == nullptr) {
      ComPtr<ID3D11Device> device;
      context->GetDevice(&device);
      const D3D11_QUERY_DESC disjoint_desc = {D3D11_QUERY_TIMESTAMP_DISJOINT, 0u};
      const D3D11_QUERY_DESC stamp_desc = {D3D11_QUERY_TIMESTAMP, 0u};
      bool ok = SUCCEEDED(device->CreateQuery(&disjoint_desc, &slot.disjoint));
      for (auto& stamp : slot.stamps) ok = ok && SUCCEEDED(device->CreateQuery(&stamp_desc, &stamp));
      if (!ok) {
        failed = true;
        slot = {};
        reshade::log::message(reshade::log::level::warning, (std::string(LOG_PREFIX) + "FAILED: could not create the GPU timestamp queries; DLAA timing is off").c_str());
        return false;
      }
    }
    slot.preset = preset;
    slot.width = width;
    slot.height = height;
    context->Begin(slot.disjoint.Get());
    context->End(slot.stamps[0].Get());
    active = &slot;
    return true;
  }

  // Stamps T1 (after the evaluate) or T2 (after copy back + RCAS).
  void Stamp(ID3D11DeviceContext* context, size_t index) const {
    if (active != nullptr) context->End(active->stamps[index].Get());
  }

  // Closes the disjoint query. A frame that did not reach T2 is not measured.
  void End(ID3D11DeviceContext* context, bool complete) {
    if (active == nullptr) return;
    context->End(active->disjoint.Get());
    active->pending = complete;
    active = nullptr;
    ++counter;
    Poll(context);
  }

  void Reset() { *this = {}; }

 private:
  struct Slot {
    ComPtr<ID3D11Query> disjoint;
    std::array<ComPtr<ID3D11Query>, 3> stamps;
    bool pending = false;
    int32_t preset = 0;
    uint32_t width = 0u;
    uint32_t height = 0u;
  };

  // Reads the set issued three frames ago (the one the next Begin reuses last); never flushes or waits.
  void Poll(ID3D11DeviceContext* context) {
    Slot& slot = slots[(counter + 1u) % RING];
    if (!slot.pending) return;
    D3D11_QUERY_DATA_TIMESTAMP_DISJOINT disjoint = {};
    if (context->GetData(slot.disjoint.Get(), &disjoint, sizeof(disjoint), D3D11_ASYNC_GETDATA_DONOTFLUSH) != S_OK) return;
    std::array<uint64_t, 3> stamps = {};
    for (size_t i = 0u; i < stamps.size(); ++i) {
      if (context->GetData(slot.stamps[i].Get(), &stamps[i], sizeof(uint64_t), D3D11_ASYNC_GETDATA_DONOTFLUSH) != S_OK) return;
    }
    slot.pending = false;
    if (disjoint.Disjoint != FALSE || disjoint.Frequency == 0u) return;
    if (slot.preset != accumulated_preset) {
      accumulated_preset = slot.preset;
      frames = 0u;
      evaluate_sum = copy_sum = evaluate_max = 0.0;
    }
    const double to_ms = 1000.0 / static_cast<double>(disjoint.Frequency);
    const double evaluate_ms = static_cast<double>(stamps[1] - stamps[0]) * to_ms;
    evaluate_sum += evaluate_ms;
    evaluate_max = std::max(evaluate_max, evaluate_ms);
    copy_sum += static_cast<double>(stamps[2] - stamps[1]) * to_ms;
    if (++frames < LOG_FRAMES) return;
    reshade::log::message(reshade::log::level::info,
                          std::format("{}GPU time over {} frames: NGX evaluate avg {:.3f} ms (max {:.3f}), copy back + RCAS avg {:.3f} ms, preset {}, {}x{}", LOG_PREFIX, frames,
                                      evaluate_sum / frames, evaluate_max, copy_sum / frames, slot.preset, slot.width, slot.height)
                              .c_str());
    frames = 0u;
    evaluate_sum = copy_sum = evaluate_max = 0.0;
  }

  std::array<Slot, RING> slots;
  Slot* active = nullptr;
  uint64_t counter = 0u;
  bool failed = false;
  int32_t accumulated_preset = -1;
  uint32_t frames = 0u;
  double evaluate_sum = 0.0;
  double evaluate_max = 0.0;
  double copy_sum = 0.0;
};

static GpuTimer gpu_timer;

// Also the device destruction and detach handler: the textures go before the device, NGX is shut down with it.
inline void ReleaseAll() {
  reconstruction.Reset();
  gpu_timer.Reset();
  resources = {};
  previous_frame = 0u;
  applied_frame = 0u;
  logged_preset = -1;
}

// One handler for Draw and DrawIndexed. Runs before the bloom prefilter draw executes.
template <typename Arguments>
inline command_action::CallbackResult<command_action::CommandContext<Arguments>> HandleDraw(
    command_action::CommandContext<Arguments>* context) {
  auto* commands = context->cmd_list;
  if (disabled) {
    SetJitter(false);
    return {};
  }
  if (!IsImmediateContext(commands)) return {};
  const uint64_t frame = frame_index;
  if (RequestedMode() <= 0 && features::dlaa < 0.5f) {
    SetJitter(false);
    previous_frame = 0u;
    return {};
  }
  if (!motion_vectors::Active()) {
    LogFailure(Event::MV_INACTIVE, "the motion vector system is not running (no motion vector layout for this title); DLAA stays off");
    return {};
  }
  if (applied_frame == frame) return {};
  SetJitter(true);

  const bool completed = [&]() {
    try {
      auto* native_context = reinterpret_cast<ID3D11DeviceContext*>(static_cast<uintptr_t>(commands->get_native()));
      ComPtr<ID3D11Device> native_device;
      native_context->GetDevice(&native_device);

      ComPtr<ID3D11Texture2D> scene_depth;
      if (const auto depth_resource = motion_vectors::GetSceneDepth(); depth_resource == nullptr || FAILED(depth_resource.As(&scene_depth))) {
        LogFailure(Event::DEPTH_NOT_READY, "the motion vector system has no scene depth when the bloom prefilter draw runs");
        return false;
      }
      D3D11_TEXTURE2D_DESC depth_desc = {};
      scene_depth->GetDesc(&depth_desc);
      DXGI_FORMAT depth_copy_format = DXGI_FORMAT_UNKNOWN;
      DXGI_FORMAT depth_view_format = DXGI_FORMAT_UNKNOWN;
      switch (depth_desc.Format) {
        case DXGI_FORMAT_R32G8X24_TYPELESS:
        case DXGI_FORMAT_D32_FLOAT_S8X24_UINT:
          depth_copy_format = DXGI_FORMAT_R32G8X24_TYPELESS;
          depth_view_format = DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS;
          break;
        case DXGI_FORMAT_R24G8_TYPELESS:
        case DXGI_FORMAT_D24_UNORM_S8_UINT:
          depth_copy_format = DXGI_FORMAT_R24G8_TYPELESS;
          depth_view_format = DXGI_FORMAT_R24_UNORM_X8_TYPELESS;
          break;
        case DXGI_FORMAT_R32_TYPELESS:
        case DXGI_FORMAT_D32_FLOAT:
          depth_copy_format = DXGI_FORMAT_R32_TYPELESS;
          depth_view_format = DXGI_FORMAT_R32_FLOAT;
          break;
        case DXGI_FORMAT_R16_TYPELESS:
        case DXGI_FORMAT_D16_UNORM:
          depth_copy_format = DXGI_FORMAT_R16_TYPELESS;
          depth_view_format = DXGI_FORMAT_R16_UNORM;
          break;
        default:
          break;
      }
      if (depth_copy_format == DXGI_FORMAT_UNKNOWN || depth_desc.SampleDesc.Count != 1u || depth_desc.ArraySize != 1u) {
        LogFailure(Event::DEPTH_FORMAT, std::format("unsupported scene depth: DXGI format {}, samples {}, array {}", static_cast<uint32_t>(depth_desc.Format),
                                                    depth_desc.SampleDesc.Count, depth_desc.ArraySize));
        return false;
      }

      // The scene colour is the first bound pixel shader texture with the depth's size.
      ComPtr<ID3D11Texture2D> scene_color;
      D3D11_TEXTURE2D_DESC color_desc = {};
      uint32_t scene_slot = 0u;
      std::array<ID3D11ShaderResourceView*, SCENE_SLOT_SCAN_COUNT> views = {};
      native_context->PSGetShaderResources(0u, static_cast<UINT>(views.size()), views.data());
      for (uint32_t slot = 0u; slot < views.size(); ++slot) {
        if (views[slot] == nullptr) continue;
        if (scene_color == nullptr) {
          ComPtr<ID3D11Resource> resource;
          views[slot]->GetResource(&resource);
          ComPtr<ID3D11Texture2D> texture;
          D3D11_TEXTURE2D_DESC desc = {};
          if (SUCCEEDED(resource.As(&texture))) {
            texture->GetDesc(&desc);
            if (desc.Width == depth_desc.Width && desc.Height == depth_desc.Height && desc.SampleDesc.Count == 1u
                && desc.MipLevels == 1u && desc.ArraySize == 1u) {
              scene_color = texture;
              color_desc = desc;
              scene_slot = slot;
            }
          }
        }
        views[slot]->Release();
      }
      if (scene_color == nullptr) {
        LogFailure(Event::NO_SCENE_COLOR, std::format("no pixel shader texture of the {}x{} depth size is bound at the bloom prefilter draw",
                                                      depth_desc.Width, depth_desc.Height));
        return false;
      }
      constexpr std::array supported_formats = {DXGI_FORMAT_R16G16B16A16_TYPELESS, DXGI_FORMAT_R16G16B16A16_FLOAT,
                                                DXGI_FORMAT_R32G32B32A32_TYPELESS, DXGI_FORMAT_R32G32B32A32_FLOAT,
                                                DXGI_FORMAT_R11G11B10_FLOAT};
      if (std::ranges::find(supported_formats, color_desc.Format) == supported_formats.end()) {
        LogFailure(Event::SCENE_FORMAT, std::format("the scene colour (pixel shader slot {}) is {}x{} DXGI format {}, expected a float format",
                                                    scene_slot, color_desc.Width, color_desc.Height, static_cast<uint32_t>(color_desc.Format)));
        return false;
      }
      const uint32_t width = color_desc.Width;
      const uint32_t height = color_desc.Height;

      const auto vectors = motion_vectors::GetFrameData();
      if (!vectors.valid || vectors.width != width || vectors.height != height) {
        LogFailure(Event::MV_NOT_READY, std::format("no motion vectors of the {}x{} scene size this frame (valid={}, vectors {}x{}); DLAA skips such frames",
                                                    width, height, vectors.valid, vectors.width, vectors.height));
        return false;
      }
      D3D11_TEXTURE2D_DESC vectors_desc = {};
      vectors.vectors->GetDesc(&vectors_desc);
      if (vectors_desc.Format != DXGI_FORMAT_R16G16_FLOAT) {
        LogFailure(Event::MV_FORMAT, std::format("the motion vector texture is DXGI format {}, expected R16G16_FLOAT", static_cast<uint32_t>(vectors_desc.Format)));
        return false;
      }
      const auto color_format = static_cast<DXGI_FORMAT>(reshade::api::format_to_default_typed(static_cast<reshade::api::format>(color_desc.Format), 0));
      LogInfo(Event::SCENE_INPUT,
              std::format("hook draw 0x{:08X} seen: scene colour from pixel shader slot {}, DXGI format {} (copied as {}), {}x{}; scene depth DXGI format {}",
                          BLOOM_PREFILTER_HASH, scene_slot, static_cast<uint32_t>(color_desc.Format), static_cast<uint32_t>(color_format), width, height,
                          static_cast<uint32_t>(depth_desc.Format)));

      const auto init_result = reconstruction.TryInitialize(native_device.Get(), PROJECT_ID, ENGINE_VERSION,
                                                            renodx::utils::path::GetExecutableBasePath().c_str());
      if (NVSDK_NGX_SUCCEED(init_result)) {
        LogInfo(Event::NGX_INIT, std::format("NGX D3D11 initialised, DLSS supported (result {:#x})", static_cast<uint32_t>(init_result)));
      } else {
        LogFailure(Event::NGX_INIT, std::format("NGX could not start DLSS (result {:#x}; no RTX card, an old driver or nvngx_dlss.dll unusable); DLAA stays off",
                                                static_cast<uint32_t>(init_result)));
        dlss_unsupported = true;
        disabled = true;
        SetJitter(false);
        return false;
      }

      if (resources.width != width || resources.height != height || resources.color_format != color_format || resources.depth_copy_format != depth_copy_format) {
        resources = {};
        resources.width = width;
        resources.height = height;
        resources.color_format = color_format;
        resources.depth_copy_format = depth_copy_format;
        resources.color_desc = {.Width = width, .Height = height, .MipLevels = 1u, .ArraySize = 1u, .Format = color_format,
                                .SampleDesc = {.Count = 1u}, .Usage = D3D11_USAGE_DEFAULT, .BindFlags = D3D11_BIND_SHADER_RESOURCE};
        const D3D11_TEXTURE2D_DESC depth_copy_desc = {.Width = width, .Height = height, .MipLevels = 1u, .ArraySize = 1u, .Format = depth_copy_format,
                                                      .SampleDesc = {.Count = 1u}, .Usage = D3D11_USAGE_DEFAULT, .BindFlags = D3D11_BIND_SHADER_RESOURCE};
        const D3D11_SHADER_RESOURCE_VIEW_DESC depth_copy_view_desc = {
            .Format = depth_view_format, .ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D, .Texture2D = {.MostDetailedMip = 0u, .MipLevels = 1u}};
        const D3D11_TEXTURE2D_DESC depth_texture_desc = {.Width = width, .Height = height, .MipLevels = 1u, .ArraySize = 1u, .Format = DXGI_FORMAT_R32_FLOAT,
                                                         .SampleDesc = {.Count = 1u}, .Usage = D3D11_USAGE_DEFAULT,
                                                         .BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS};
        if (FAILED(native_device->CreateTexture2D(&resources.color_desc, nullptr, &resources.color))
            || FAILED(native_device->CreateTexture2D(&depth_copy_desc, nullptr, &resources.depth_copy))
            || FAILED(native_device->CreateShaderResourceView(resources.depth_copy.Get(), &depth_copy_view_desc, &resources.depth_copy_view))
            || FAILED(native_device->CreateTexture2D(&depth_texture_desc, nullptr, &resources.depth))
            || FAILED(native_device->CreateUnorderedAccessView(resources.depth.Get(), nullptr, &resources.depth_uav))
            || FAILED(native_device->CreateComputeShader(__dlaa_depth_copy.data(), __dlaa_depth_copy.size(), nullptr, &resources.depth_shader))) {
          LogFailure(Event::RESOURCES, std::format("could not create the {}x{} DLAA textures (colour DXGI format {}, depth DXGI format {})", width, height,
                                                   static_cast<uint32_t>(color_format), static_cast<uint32_t>(depth_copy_format)));
          disabled = true;
          resources = {};
          return false;
        }

        // RCAS is optional: if any part fails the DLAA result is copied back unsharpened.
        const CD3D11_BUFFER_DESC constants_desc(16u, D3D11_BIND_CONSTANT_BUFFER);
        D3D11_TEXTURE2D_DESC rcas_desc = resources.color_desc;
        rcas_desc.BindFlags = D3D11_BIND_UNORDERED_ACCESS;
        if (FAILED(native_device->CreateComputeShader(__dlaa_rcas.data(), __dlaa_rcas.size(), nullptr, &resources.rcas_shader))
            || FAILED(native_device->CreateBuffer(&constants_desc, nullptr, &resources.rcas_constants))
            || FAILED(native_device->CreateShaderResourceView(resources.color.Get(), nullptr, &resources.rcas_source_view))
            || FAILED(native_device->CreateTexture2D(&rcas_desc, nullptr, &resources.rcas_texture))
            || FAILED(native_device->CreateUnorderedAccessView(resources.rcas_texture.Get(), nullptr, &resources.rcas_view))) {
          LogFailure(Event::RCAS_UNAVAILABLE, std::format("could not create the RCAS shader or its views for DXGI format {}; DLAA runs without sharpening", static_cast<uint32_t>(color_format)));
          resources.rcas_view.Reset();
          resources.rcas_texture.Reset();
          resources.rcas_source_view.Reset();
          resources.rcas_constants.Reset();
          resources.rcas_shader.Reset();
        }
      }

      const StateGuard state(native_context);
      const PredicationGuard predication(native_context);
      const OutputMergerGuard output_merger(native_context);
      bool vectors_ready = false;
      {
        const renodx::utils::dlss::d3d11::ComputeState compute_state(native_context);
        native_context->CopyResource(resources.color.Get(), scene_color.Get());
        native_context->CopyResource(resources.depth_copy.Get(), scene_depth.Get());

        ID3D11ShaderResourceView* depth_srv = resources.depth_copy_view.Get();
        ID3D11UnorderedAccessView* depth_uav = resources.depth_uav.Get();
        native_context->CSSetShader(resources.depth_shader.Get(), nullptr, 0u);
        native_context->CSSetShaderResources(0u, 1u, &depth_srv);
        native_context->CSSetUnorderedAccessViews(0u, 1u, &depth_uav, nullptr);
        native_context->Dispatch((width + 7u) / 8u, (height + 7u) / 8u, 1u);

        // The sentinel pixels no scene draw wrote are filled before the vectors are read.
        vectors_ready = vectors.filled || motion_vectors::Fill(native_context);
      }
      if (!vectors_ready) {
        LogFailure(Event::MV_FILL, "motion_vectors::Fill refused; DLAA skips this frame");
        return false;
      }

      const bool reset = previous_frame == 0u || previous_frame + 1u != frame || vectors.reset;
      if (vectors.reset && previous_frame != 0u) {
        LogInfo(Event::MV_RESET, std::format("the motion vector system asked for a history reset (frame {}: first frame with vectors, a gap, a resolution change or a camera cut)", frame));
      }
      const int32_t mv_flip = MotionVectorFlip();
      const int32_t jitter_flip = JitterFlip();
      // Indexed by the DLAA Model setting's labels; E and F are not in nvngx_host::RenderPreset, so the native values are used directly
      static constexpr std::array PRESETS = {NVSDK_NGX_DLSS_Hint_Render_Preset_Default, NVSDK_NGX_DLSS_Hint_Render_Preset_E, NVSDK_NGX_DLSS_Hint_Render_Preset_F,
                                             NVSDK_NGX_DLSS_Hint_Render_Preset_J, NVSDK_NGX_DLSS_Hint_Render_Preset_K, NVSDK_NGX_DLSS_Hint_Render_Preset_L,
                                             NVSDK_NGX_DLSS_Hint_Render_Preset_M};
      const int32_t preset_index = std::clamp(static_cast<int32_t>(features::dlaa_preset), 0, static_cast<int32_t>(PRESETS.size()) - 1);
      gpu_timer.Begin(native_context, preset_index, width, height);
      const auto evaluate_result = reconstruction.TryEvaluate(
          native_context, resources.color.Get(), resources.color_desc, resources.depth.Get(), vectors.vectors.Get(), nullptr,
          vectors.jitter_pixels[0] * ((jitter_flip & 1) != 0 ? -1.f : 1.f), vectors.jitter_pixels[1] * ((jitter_flip & 2) != 0 ? -1.f : 1.f), reset,
          PRESETS[preset_index], FEATURE_FLAGS,
          static_cast<float>(width) * ((mv_flip & 1) != 0 ? -1.f : 1.f), static_cast<float>(height) * ((mv_flip & 2) != 0 ? -1.f : 1.f));
      gpu_timer.Stamp(native_context, 1u);
      LogInfo(Event::FIRST_EVALUATE, std::format("first NGX DLSS evaluate result={:#x} (frame {}, reset={}, jitter {:.3f},{:.3f} px, flips mv={} jitter={})",
                                                 static_cast<uint32_t>(evaluate_result), frame, reset, vectors.jitter_pixels[0], vectors.jitter_pixels[1], mv_flip, jitter_flip));
      if (NVSDK_NGX_FAILED(evaluate_result)) {
        LogFailure(Event::EVALUATE, std::format("NGX DLSS evaluate returned {:#x}; this frame keeps the vanilla scene colour", static_cast<uint32_t>(evaluate_result)));
        gpu_timer.End(native_context, false);
        return false;
      }
      if (logged_preset != preset_index) {
        logged_preset = preset_index;
        LogOnce(Event::FEATURE_CREATED, reshade::log::level::info,
                std::format("DLSS feature created: DLAA {}x{}, colour DXGI format {}, preset index {}, HDR, inverted depth, auto exposure (later preset changes recreate it)",
                            width, height, static_cast<uint32_t>(color_format), preset_index));
      }

      const float sharpness = std::clamp(features::rcas_sharpness, 0.f, 1.f);
      bool sharpened = false;
      if (sharpness > RCAS_MIN_SHARPNESS && resources.rcas_view != nullptr) {
        const renodx::utils::dlss::d3d11::ComputeState compute_state(native_context);
        const std::array<float, 4> constants = {std::exp2(-RCAS_MAX_STOPS * (1.f - sharpness)), 0.f, 0.f, 0.f};
        native_context->UpdateSubresource(resources.rcas_constants.Get(), 0u, nullptr, constants.data(), 0u, 0u);
        ID3D11Buffer* constant_buffer = resources.rcas_constants.Get();
        ID3D11ShaderResourceView* source_view = resources.rcas_source_view.Get();
        ID3D11UnorderedAccessView* output_view = resources.rcas_view.Get();
        native_context->CSSetShader(resources.rcas_shader.Get(), nullptr, 0u);
        native_context->CSSetConstantBuffers(0u, 1u, &constant_buffer);
        native_context->CSSetShaderResources(0u, 1u, &source_view);
        native_context->CSSetUnorderedAccessViews(0u, 1u, &output_view, nullptr);
        native_context->Dispatch((width + 7u) / 8u, (height + 7u) / 8u, 1u);
        sharpened = true;
        LogInfo(Event::RCAS_APPLIED, std::format("RCAS applied after DLAA (sharpness {:.2f}, scale {:.3f}, {}x{})", sharpness, constants[0], width, height));
      }
      native_context->CopyResource(scene_color.Get(), sharpened ? static_cast<ID3D11Resource*>(resources.rcas_texture.Get()) : resources.color.Get());
      gpu_timer.Stamp(native_context, 2u);
      gpu_timer.End(native_context, true);
      LogInfo(Event::FIRST_COPY_BACK, std::format("first copy back into the scene colour done (frame {})", frame));
      return true;
    } catch (const std::exception& error) {
      gpu_timer.End(reinterpret_cast<ID3D11DeviceContext*>(static_cast<uintptr_t>(commands->get_native())), false);
      LogFailure(Event::EXCEPTION, std::string("the DLAA pass threw: ") + error.what());
      return false;
    }
  }();
  previous_frame = (completed ? frame : 0u);
  if (completed) applied_frame = frame;
  return {};
}

struct DrawCallback {
  using DrawContext = command_action::CommandContext<command_action::DrawArguments>;
  using DrawIndexedContext = command_action::CommandContext<command_action::DrawIndexedArguments>;

  command_action::CallbackResult<DrawContext> operator()(DrawContext& context) const { return HandleDraw(&context); }
  command_action::CallbackResult<DrawIndexedContext> operator()(DrawIndexedContext& context) const { return HandleDraw(&context); }
};

// SMAA while DLAA replaced the scene colour this frame: the edge and weight passes are skipped, and the neighborhood blend copies its
// input to its target when the formats match (otherwise it is drawn normally, with the cancelled passes' weights stale). The blend
// also starts the UI phase (ui.hpp): its callback is registered earlier, so it ran before this copy bypasses the draw.
struct SmaaCallback {
  template <typename Context>
  command_action::CallbackResult<Context> operator()(Context& context) const {
    if (applied_frame == 0u || applied_frame != frame_index || !IsImmediateContext(context.cmd_list)) return {};
    if (context.matched_shader_hash != SMAA_BLEND_HASH) {
      LogInfo(Event::SMAA_BYPASSED, std::format("SMAA bypassed while DLAA runs: edge 0x{:08X} and weight 0x{:08X} passes skipped (first seen: 0x{:08X}), blend 0x{:08X} copied",
                                                SMAA_EDGE_HASH, SMAA_WEIGHT_HASH, context.matched_shader_hash, SMAA_BLEND_HASH));
      return {.bypass = true};
    }
    auto* native_context = reinterpret_cast<ID3D11DeviceContext*>(static_cast<uintptr_t>(context.cmd_list->get_native()));
    ComPtr<ID3D11RenderTargetView> target_view;
    ComPtr<ID3D11ShaderResourceView> source_view;
    native_context->OMGetRenderTargets(1u, target_view.GetAddressOf(), nullptr);
    native_context->PSGetShaderResources(0u, 1u, source_view.GetAddressOf());
    ComPtr<ID3D11Resource> destination;
    ComPtr<ID3D11Resource> source;
    if (target_view != nullptr) target_view->GetResource(destination.GetAddressOf());
    if (source_view != nullptr) source_view->GetResource(source.GetAddressOf());
    ComPtr<ID3D11Texture2D> destination_texture;
    ComPtr<ID3D11Texture2D> source_texture;
    if (destination == nullptr || source == nullptr || destination == source || FAILED(destination.As(&destination_texture)) || FAILED(source.As(&source_texture))) {
      LogFailure(Event::SMAA_COPY_UNAVAILABLE, "the SMAA blend draw has no usable source and target texture; it is drawn normally");
      return {};
    }
    D3D11_TEXTURE2D_DESC destination_desc = {};
    D3D11_TEXTURE2D_DESC source_desc = {};
    destination_texture->GetDesc(&destination_desc);
    source_texture->GetDesc(&source_desc);
    if (destination_desc.Width != source_desc.Width || destination_desc.Height != source_desc.Height || destination_desc.Format != source_desc.Format
        || destination_desc.SampleDesc.Count != source_desc.SampleDesc.Count || destination_desc.SampleDesc.Quality != source_desc.SampleDesc.Quality) {
      LogFailure(Event::SMAA_COPY_UNAVAILABLE, std::format("the SMAA blend source ({}x{}, DXGI format {}) and target ({}x{}, format {}) differ; it is drawn normally",
                                                           source_desc.Width, source_desc.Height, static_cast<uint32_t>(source_desc.Format),
                                                           destination_desc.Width, destination_desc.Height, static_cast<uint32_t>(destination_desc.Format)));
      return {};
    }
    native_context->CopyResource(destination.Get(), source.Get());
    return {.bypass = true};
  }
};

inline void OnPresent(reshade::api::command_queue* queue, reshade::api::swapchain* /*swapchain*/, const reshade::api::rect* /*source_rect*/,
                      const reshade::api::rect* /*dest_rect*/, uint32_t /*dirty_rect_count*/, const reshade::api::rect* /*dirty_rects*/) {
  if (queue->get_device()->get_api() == reshade::api::device_api::d3d11) ++frame_index;
}

inline void OnDestroyDevice(reshade::api::device* /*device*/) {
  ReleaseAll();
}

}  // namespace internal

// Detach: unregister everything Use registered and release NGX and the textures while the device is still alive.
inline void Configure(DWORD fdw_reason) {
  if (fdw_reason != DLL_PROCESS_DETACH) return;
  if (internal::registered) {
    internal::registered = false;
    reshade::unregister_event<reshade::addon_event::destroy_device>(internal::OnDestroyDevice);
    reshade::unregister_event<reshade::addon_event::present>(internal::OnPresent);
    renodx::utils::command_action::Unregister(internal::SmaaCallback{});
    renodx::utils::command_action::Unregister(internal::DrawCallback{});
  }
  internal::ReleaseAll();
}

// After telltale::motion_vectors::Use. Attach only: check the prerequisites and register the callbacks.
inline void Use(DWORD fdw_reason) {
  if (fdw_reason != DLL_PROCESS_ATTACH || internal::registered) return;
  internal::LogInfo(internal::Event::ARMED,
                    std::format("dev switch Dlaa={}, setting {}, nvngx_dlss.dll {} (Batman only; NGX starts on the first DLAA frame)", RequestedMode(),
                                (features::dlaa >= 0.5f ? "on" : "off"), (HasDlssDll() ? "present" : "missing")));
  if (!HasDlssDll()) {
    if (Wanted()) internal::LogFailure(internal::Event::NGX_INIT, "nvngx_dlss.dll is missing next to the exe; DLAA stays off");
    return;
  }
  switch (CurrentTitle()) {
    case Title::BATMAN_S1:
    case Title::BATMAN_S2:
      break;
    case Title::WALKING_DEAD_DEFINITIVE:
      reshade::log::message(reshade::log::level::info, "telltale: dlaa: not available yet for The Walking Dead; nothing registered");
      return;
    case Title::UNKNOWN:
      return;
  }
  internal::registered = true;
  renodx::utils::command_action::Register(
      internal::DrawCallback{}, {.shader_hash = internal::BLOOM_PREFILTER_HASH, .command_types = renodx::utils::command_action::COMMAND_TYPE_DIRECT_DRAW});
  for (const uint32_t hash : {internal::SMAA_EDGE_HASH, internal::SMAA_WEIGHT_HASH, internal::SMAA_BLEND_HASH}) {
    renodx::utils::command_action::Register(
        internal::SmaaCallback{}, {.shader_hash = hash, .command_types = renodx::utils::command_action::COMMAND_TYPE_DIRECT_DRAW});
  }
  reshade::register_event<reshade::addon_event::present>(internal::OnPresent);
  reshade::register_event<reshade::addon_event::destroy_device>(internal::OnDestroyDevice);
}

}  // namespace telltale::dlaa
