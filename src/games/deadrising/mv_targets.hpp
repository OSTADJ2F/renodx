/*
 * Copyright (C) 2026 Carlos Lopez
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include <include/reshade.hpp>

#include <d3d11.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <format>
#include <vector>

#include "./mv_capture.hpp"
#include "./upscale_patch.hpp"

// Motion vector render target and its binding. The main-pass draws (material VS, PS bound, scene RGBA16F target at back buffer
// size) get an RG16F target at RTV slot 1, cleared to the "not written" sentinel at the first main-pass draw of each frame, and the
// previous matrix map at VS t2. The previous-frame constants of each draw are written into its b0 at unmap (mv_capture.hpp).
namespace deadrising_mv {

namespace internal {

constexpr float MV_NOT_WRITTEN = 65504.f;
constexpr uint32_t PREV_MATRIX_MAP_SLOT = 2;
constexpr auto MV_FORMAT = reshade::api::format::r16g16_float;

struct MvTarget {
  reshade::api::device* device;
  reshade::api::resource resource;
  reshade::api::resource_view rtv;
  uint32_t width;
  uint32_t height;
  bool failed;  // creation failed at this size; retried when the size changes
};

inline MvTarget mv_target;
constexpr const char* MV_DUMP_PATH = R"(C:\Stuff\RenoDX\deadrising\re\velocity\runtime\mv_dump.bin)";
constexpr const char* FINAL_MV_DUMP_PATH = R"(C:\Stuff\RenoDX\deadrising\re\velocity\runtime\mv_final_dump.bin)";
constexpr uint32_t DEPTH_CACHE_SIZE = 64;

// Scene depth: an r32_float back-buffer-size texture (the engine's PS_ResolveDepth target). The latest single-sample r32_float RTV0
// of that size is the candidate; the DOF downsample's t1 confirms or replaces it.
struct DepthSource {
  uint64_t resource;
  reshade::api::format format;
  uint32_t width;
  uint32_t height;
  bool writer_pending;  // the next draw is the first one after the candidate was bound as RTV0
  bool verified;
};
inline DepthSource depth_source;

struct DepthCacheEntry {
  uint64_t rtv;
  uint64_t frame;
  uint64_t resource;
  bool candidate;
};
inline std::array<DepthCacheEntry, DEPTH_CACHE_SIZE> depth_cache;

// RG16F copy of the MV RT with the sentinel replaced by depth-reprojected camera vectors (mv_fill.hpp owns it; the handle is read by the evidence copy).
inline uint64_t final_mv_resource = 0;
inline uint64_t final_mv_frame = 0;  // frame the final MV texture was last filled on (stale-copy check in the evidence log)
inline uint64_t evidence_final_frame = 0;
inline ID3D11Texture2D* evidence_staging_final = nullptr;
constexpr float SENTINEL_THRESHOLD = 65000.f;
constexpr uint32_t DXGI_FORMAT_R16G16_FLOAT_VALUE = 34;
// Staging copy of the MV RT for the runtime check: copied at the first main-pass draw after the evidence request, mapped a frame later.
inline ID3D11Texture2D* evidence_staging = nullptr;
inline uint64_t evidence_copy_frame = 0;
inline std::atomic<uint32_t> back_buffer_width = 0;
inline std::atomic<uint32_t> back_buffer_height = 0;

}  // namespace internal

// Call once per present with the swapchain: the motion vector target follows the back buffer size.
inline void NoteBackBuffer(reshade::api::swapchain* swapchain) {
  if (!internal::capture_active.load(std::memory_order_relaxed)) return;
  reshade::api::device* device = swapchain->get_device();
  const reshade::api::resource_desc desc = device->get_resource_desc(swapchain->get_current_back_buffer());
  internal::back_buffer_width.store(desc.texture.width, std::memory_order_relaxed);
  internal::back_buffer_height.store(desc.texture.height, std::memory_order_relaxed);
}

namespace internal {

// RTV0 of a game bind: remembered as the scene depth when it is a single-sample r32_float 2D target at back buffer size. The desc lookup
// is cached per RTV and frame (binds are far more frequent than distinct targets).
inline void NoteDepthCandidate(reshade::api::device* device, reshade::api::resource_view rtv) {
  DepthCacheEntry& entry = depth_cache[(rtv.handle >> 4) % DEPTH_CACHE_SIZE];
  if (entry.rtv != rtv.handle || entry.frame != render.frame) {
    const reshade::api::resource resource = device->get_resource_from_view(rtv);
    const reshade::api::resource_desc desc = device->get_resource_desc(resource);
    const uint32_t width = back_buffer_width.load(std::memory_order_relaxed);
    const uint32_t height = back_buffer_height.load(std::memory_order_relaxed);
    const bool depth_format = desc.texture.format == reshade::api::format::r32_float || desc.texture.format == reshade::api::format::r32_typeless;
    entry = {.rtv = rtv.handle,
             .frame = render.frame,
             .resource = resource.handle,
             .candidate = desc.type == reshade::api::resource_type::texture_2d && depth_format && desc.texture.samples == 1 && width != 0 && desc.texture.width == width &&
                          desc.texture.height == height};
    if (entry.candidate) {
      depth_source.format = reshade::api::format::r32_float;
      depth_source.width = desc.texture.width;
      depth_source.height = desc.texture.height;
    }
  }
  if (!entry.candidate) return;
  depth_source.writer_pending = true;
  if (!depth_source.verified) depth_source.resource = entry.resource;
}

// Draw-time half of the depth source tracking: names the writer PS of the candidate.
inline void NoteDepthDraw(reshade::api::command_list* cmd_list) {
  if (!capture_active.load(std::memory_order_relaxed) || !OnRenderThread() || !depth_source.writer_pending) return;
  depth_source.writer_pending = false;
  const uint32_t writer = renodx::utils::state::GetCurrentShaderHash(cmd_list, reshade::api::pipeline_stage::pixel_shader);
  LogOnce(OneShot::kMvDepthWriter, "scene depth candidate: resource {:#x} format r32_float {}x{}, first drawn by PS {:#010x} (frame {})", depth_source.resource, depth_source.width,
          depth_source.height, writer, render.frame);
}

}  // namespace internal

// on_draw of the DOF downsample (PS 0x70C710BF), which reads the scene depth at t1: confirms or replaces the depth candidate.
inline bool OnDofDraw(reshade::api::command_list* cmd_list) {
  using namespace internal;
  if (!capture_active.load(std::memory_order_relaxed) || !OnRenderThread() || depth_source.verified) return true;
  depth_source.verified = true;
  reshade::api::device* device = cmd_list->get_device();
  const reshade::api::resource_view depth_view =
      renodx::utils::state::GetBoundResourceView(cmd_list, reshade::api::shader_stage::pixel, reshade::api::descriptor_type::shader_resource_view, 1);
  const reshade::api::resource bound = (depth_view.handle != 0 ? device->get_resource_from_view(depth_view) : reshade::api::resource{0});
  const bool same = bound.handle == depth_source.resource;
  if (bound.handle != 0 && !same) depth_source.resource = bound.handle;
  LogOnce(OneShot::kMvDepthVerify, "DOF downsample t1 depth resource {:#x}: {} the candidate {:#x}{}", bound.handle, (same ? "matches" : "differs from"), depth_source.resource,
          (same ? "" : " (t1 is used instead)"));
  return true;
}

// Tracks the bound render targets so the main pass can add the motion vector target without losing the game's.
inline void OnBindRenderTargets(reshade::api::command_list* cmd_list, uint32_t count, const reshade::api::resource_view* rtvs, reshade::api::resource_view dsv) {
  if (!internal::capture_active.load(std::memory_order_relaxed) || !internal::LatchRenderThread()) return;
  internal::SyncFrame();
  if (internal::render.rebinding) return;
  if (count > 0 && rtvs[0].handle != 0) internal::NoteDepthCandidate(cmd_list->get_device(), rtvs[0]);
  internal::render.bound_rtv0 = (count > 0 ? rtvs[0].handle : 0);
  internal::render.bound_rtv1 = (count > 1 ? rtvs[1].handle : 0);
  internal::render.bound_rtv_count = count;
  internal::render.bound_dsv = dsv.handle;
}

// Valid inside the draw event after capture's own draw handler ran: a material draw with a PS whose RTV0 is a single-sample
// RGBA16F target at back buffer size.
inline bool IsMainPassDraw(reshade::api::command_list* cmd_list) {
  using namespace internal;
  if (!render.motion_valid || !render.draw_has_ps || render.bound_rtv0 == 0) return false;
  if (render.scene_rtv != render.bound_rtv0 || render.scene_rtv_frame != render.frame) {
    reshade::api::device* device = cmd_list->get_device();
    const reshade::api::resource_desc desc = device->get_resource_desc(device->get_resource_from_view(reshade::api::resource_view{render.bound_rtv0}));
    const uint32_t width = back_buffer_width.load(std::memory_order_relaxed);
    const uint32_t height = back_buffer_height.load(std::memory_order_relaxed);
    const bool scene_format = desc.texture.format == reshade::api::format::r16g16b16a16_float || desc.texture.format == reshade::api::format::r16g16b16a16_typeless;
    render.scene_rtv = render.bound_rtv0;
    render.scene_rtv_frame = render.frame;
    render.scene_rtv_is_scene = desc.type == reshade::api::resource_type::texture_2d && scene_format && desc.texture.samples == 1 && width != 0 && desc.texture.width == width &&
                                desc.texture.height == height;
  }
  return render.scene_rtv_is_scene;
}

inline void OnDestroyDevice(reshade::api::device* device) {
  if (internal::mv_target.device != device) return;
  if (internal::evidence_staging != nullptr) internal::evidence_staging->Release();
  internal::evidence_staging = nullptr;
  if (internal::evidence_staging_final != nullptr) internal::evidence_staging_final->Release();
  internal::evidence_staging_final = nullptr;
  if (internal::mv_target.rtv.handle != 0) device->destroy_resource_view(internal::mv_target.rtv);
  if (internal::mv_target.resource.handle != 0) device->destroy_resource(internal::mv_target.resource);
  internal::mv_target = {};
}

namespace internal {

inline float HalfToFloat(uint16_t half) {
  const uint32_t sign = static_cast<uint32_t>(half & 0x8000u) << 16;
  const uint32_t exponent = (half >> 10) & 0x1Fu;
  const uint32_t mantissa = half & 0x3FFu;
  if (exponent == 0) {
    const float magnitude = std::ldexp(static_cast<float>(mantissa), -24);
    return (sign != 0 ? -magnitude : magnitude);
  }
  if (exponent == 31) return std::bit_cast<float>(sign | 0x7F800000u | (mantissa << 13));
  return std::bit_cast<float>(sign | ((exponent + 112) << 23) | (mantissa << 13));
}

// Maps the staging copy, writes the mvcap stats line and the raw dump, then releases the staging texture. Leaves it in place if the GPU is not done yet.
inline void ResolveEvidence(ID3D11DeviceContext* context) {
  D3D11_MAPPED_SUBRESOURCE mapped;
  const HRESULT result = context->Map(evidence_staging, 0, D3D11_MAP_READ, D3D11_MAP_FLAG_DO_NOT_WAIT, &mapped);
  if (result == DXGI_ERROR_WAS_STILL_DRAWING) return;
  if (FAILED(result)) {
    reshade::log::message(reshade::log::level::warning, std::format("deadrising: mv evidence map failed: {:#x}", static_cast<uint32_t>(result)).c_str());
    evidence_staging->Release();
    evidence_staging = nullptr;
    if (evidence_staging_final != nullptr) evidence_staging_final->Release();
    evidence_staging_final = nullptr;
    return;
  }

  const uint32_t width = mv_target.width;
  const uint32_t height = mv_target.height;
  uint32_t sentinel = 0;
  uint32_t non_finite = 0;
  std::vector<float> magnitudes;
  magnitudes.reserve(static_cast<size_t>(width) * height);
  for (uint32_t y = 0; y < height; y++) {
    const auto* row = reinterpret_cast<const uint16_t*>(static_cast<const uint8_t*>(mapped.pData) + static_cast<size_t>(y) * mapped.RowPitch);
    for (uint32_t x = 0; x < width; x++) {
      const float mv_x = HalfToFloat(row[x * 2]);
      const float mv_y = HalfToFloat(row[x * 2 + 1]);
      if (std::fabs(mv_x) >= SENTINEL_THRESHOLD) {
        sentinel++;
      } else if (!std::isfinite(mv_x) || !std::isfinite(mv_y)) {
        non_finite++;
      } else {
        magnitudes.push_back(std::hypot(mv_x * static_cast<float>(width), mv_y * static_cast<float>(height)));
      }
    }
  }

  const auto percentile = [&magnitudes](double fraction) {
    if (magnitudes.empty()) return 0.f;
    const auto nth = magnitudes.begin() + static_cast<std::ptrdiff_t>(fraction * static_cast<double>(magnitudes.size() - 1));
    std::nth_element(magnitudes.begin(), nth, magnitudes.end());
    return *nth;
  };
  const float p50 = percentile(0.50);
  const float p90 = percentile(0.90);
  const float p99 = percentile(0.99);
  const float max = (magnitudes.empty() ? 0.f : *std::max_element(magnitudes.begin(), magnitudes.end()));
  const uint64_t pixels = static_cast<uint64_t>(width) * height;

  const auto write_dump = [width, height](const char* path, const D3D11_MAPPED_SUBRESOURCE& texture) {
    std::FILE* dump = nullptr;
    if (fopen_s(&dump, path, "wb") != 0 || dump == nullptr) {
      reshade::log::message(reshade::log::level::warning, std::format("deadrising: mv cannot open {}", path).c_str());
      return;
    }
    const std::array<uint32_t, 4> header = {width, height, DXGI_FORMAT_R16G16_FLOAT_VALUE, 0};
    std::fwrite(header.data(), sizeof(uint32_t), header.size(), dump);
    for (uint32_t y = 0; y < height; y++) {
      std::fwrite(static_cast<const uint8_t*>(texture.pData) + static_cast<size_t>(y) * texture.RowPitch, 4, width, dump);
    }
    std::fclose(dump);
  };
  write_dump(MV_DUMP_PATH, mapped);

  // The final MV texture (sentinel replaced by the fill pass) was copied in the same frame; its sentinel fraction is expected to be 0. The copy was queued a frame ago, so the blocking map does not stall.
  double final_sentinel_fraction = -1.0;
  if (evidence_staging_final != nullptr) {
    D3D11_MAPPED_SUBRESOURCE final_mapped;
    if (SUCCEEDED(context->Map(evidence_staging_final, 0, D3D11_MAP_READ, 0, &final_mapped))) {
      uint32_t final_sentinel = 0;
      for (uint32_t y = 0; y < height; y++) {
        const auto* row = reinterpret_cast<const uint16_t*>(static_cast<const uint8_t*>(final_mapped.pData) + static_cast<size_t>(y) * final_mapped.RowPitch);
        for (uint32_t x = 0; x < width; x++) {
          if (std::fabs(HalfToFloat(row[x * 2])) >= SENTINEL_THRESHOLD) final_sentinel++;
        }
      }
      final_sentinel_fraction = static_cast<double>(final_sentinel) / static_cast<double>(pixels);
      write_dump(FINAL_MV_DUMP_PATH, final_mapped);
      context->Unmap(evidence_staging_final, 0);
    }
    evidence_staging_final->Release();
    evidence_staging_final = nullptr;
  }

  if (capture_file != nullptr) {
    std::fprintf(capture_file,
                 "mv_evidence: size=%ux%u sentinel_fraction=%.6f sentinel=%u non_sentinel=%zu non_finite=%u mv_px_p50=%.4f mv_px_p90=%.4f mv_px_p99=%.4f mv_px_max=%.4f dump=%s final_sentinel_fraction=%.6f final_dump=%s copy_frame=%llu raw_frame=%llu final_frame=%llu final_stale=%d\n",
                 width, height, static_cast<double>(sentinel) / static_cast<double>(pixels), sentinel, magnitudes.size(), non_finite, p50, p90, p99, max, MV_DUMP_PATH, final_sentinel_fraction,
                 FINAL_MV_DUMP_PATH, static_cast<unsigned long long>(evidence_copy_frame), static_cast<unsigned long long>(evidence_copy_frame - 1),
                 static_cast<unsigned long long>(evidence_final_frame), static_cast<int>(evidence_final_frame != evidence_copy_frame - 1));
    std::fflush(capture_file);
  }
  context->Unmap(evidence_staging, 0);
  evidence_staging->Release();
  evidence_staging = nullptr;
  reshade::log::message(reshade::log::level::info, std::format("deadrising: mv evidence written ({}x{}, sentinel fraction {:.4f}, final sentinel fraction {:.4f})", width, height,
                                                               static_cast<double>(sentinel) / static_cast<double>(pixels), final_sentinel_fraction).c_str());
}

}  // namespace internal

namespace internal {

inline void HandleMainPassDraw(reshade::api::command_list* cmd_list) {
  if (!IsMainPassDraw(cmd_list)) return;
  if (deadrising_upscale::internal::phase.load(std::memory_order_relaxed) == deadrising_upscale::internal::Phase::kScene) {
    render.main_rtv0 = render.bound_rtv0;
    render.main_rtv0_frame = render.frame;
  }
  reshade::api::device* device = cmd_list->get_device();
  if (device->get_api() == reshade::api::device_api::d3d11) {
    GpuTimestamp(reinterpret_cast<ID3D11DeviceContext*>(cmd_list->get_native()), GpuStamp::kMainBegin);
  }
  // NO-RTV1 and CAPTURE-ONLY (ablation) skip everything below: target creation, clear, RTV1 bind/unbind, blend query and the t2 push.
  const CaptureMode mode = capture_mode.load(std::memory_order_relaxed);
  if (mode == CaptureMode::kNoRtv1 || mode == CaptureMode::kCaptureOnly) return;
  const uint32_t width = back_buffer_width.load(std::memory_order_relaxed);
  const uint32_t height = back_buffer_height.load(std::memory_order_relaxed);

  if (mv_target.device != device || mv_target.width != width || mv_target.height != height) {
    if (evidence_staging != nullptr) evidence_staging->Release();
    evidence_staging = nullptr;
    if (evidence_staging_final != nullptr) evidence_staging_final->Release();
    evidence_staging_final = nullptr;
    mv_evidence_requested.store(false, std::memory_order_relaxed);
    if (mv_target.device != nullptr) {
      if (mv_target.rtv.handle != 0) mv_target.device->destroy_resource_view(mv_target.rtv);
      if (mv_target.resource.handle != 0) mv_target.device->destroy_resource(mv_target.resource);
    }
    mv_target = {.device = device, .width = width, .height = height};
    const bool created = device->create_resource(reshade::api::resource_desc(width, height, 1, 1, MV_FORMAT, 1, reshade::api::memory_heap::gpu_only,
                                                                             reshade::api::resource_usage::render_target | reshade::api::resource_usage::shader_resource),
                                                 nullptr, reshade::api::resource_usage::render_target, &mv_target.resource)
                         && device->create_resource_view(mv_target.resource, reshade::api::resource_usage::render_target, reshade::api::resource_view_desc(MV_FORMAT),
                                                         &mv_target.rtv);
    if (created) {
      LogOnce(OneShot::kMvTarget, "motion vector target created: format r16g16_float, {}x{} (recreated on size change)", width, height);
    } else {
      mv_target.failed = true;
      reshade::log::message(reshade::log::level::warning, std::format("deadrising: mv motion vector target creation failed at {}x{}", width, height).c_str());
    }
  }
  if (mv_target.failed) return;

  const bool first_in_frame = render.main_pass_frame != render.frame;
  render.main_pass_frame = render.frame;
  if (first_in_frame) {
    deadrising_upscale::OnMainPassDraw(cmd_list);
  }
  if (first_in_frame && device->get_api() == reshade::api::device_api::d3d11) {
    // Runtime check evidence: the MV RT still holds the previous frame here (the clear below has not run).
    auto* context = reinterpret_cast<ID3D11DeviceContext*>(cmd_list->get_native());
    if (evidence_staging != nullptr && render.frame > evidence_copy_frame) ResolveEvidence(context);
    if (evidence_staging == nullptr && mv_evidence_requested.exchange(false, std::memory_order_relaxed)) {
      auto* source = reinterpret_cast<ID3D11Texture2D*>(mv_target.resource.handle);
      D3D11_TEXTURE2D_DESC desc;
      source->GetDesc(&desc);
      desc.Usage = D3D11_USAGE_STAGING;
      desc.BindFlags = 0;
      desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
      desc.MiscFlags = 0;
      ID3D11Device* native_device = nullptr;
      source->GetDevice(&native_device);
      if (native_device != nullptr && SUCCEEDED(native_device->CreateTexture2D(&desc, nullptr, &evidence_staging))) {
        context->CopyResource(evidence_staging, source);
        if (final_mv_resource != 0 && SUCCEEDED(native_device->CreateTexture2D(&desc, nullptr, &evidence_staging_final))) {
          context->CopyResource(evidence_staging_final, reinterpret_cast<ID3D11Texture2D*>(final_mv_resource));
          evidence_final_frame = final_mv_frame;
        }
        evidence_copy_frame = render.frame;
        LogOnce(OneShot::kMvEvidence, "motion vector evidence copy queued at frame {}", render.frame);
      }
      if (native_device != nullptr) native_device->Release();
    }
  }
  if (first_in_frame) {
    const std::array<float, 4> not_written = {MV_NOT_WRITTEN, MV_NOT_WRITTEN, 0.f, 0.f};
    cmd_list->clear_render_target_view(mv_target.rtv, not_written.data());
  }

  // Blended draws (transparents, particles) must not write MVs: drop RTV1 for them; the next opaque draw rebinds it.
  bool blended = false;
  if (device->get_api() == reshade::api::device_api::d3d11) {
    render.stats.blend_queries++;
    ID3D11BlendState* blend_state = nullptr;
    reinterpret_cast<ID3D11DeviceContext*>(cmd_list->get_native())->OMGetBlendState(&blend_state, nullptr, nullptr);
    if (blend_state != nullptr) {
      D3D11_BLEND_DESC blend_desc;
      blend_state->GetDesc(&blend_desc);
      blend_state->Release();
      blended = blend_desc.RenderTarget[0].BlendEnable != FALSE;
    }
  }
  if (blended) {
    render.stats.blended_draws++;
    if (render.bound_rtv1 == mv_target.rtv.handle) {
      const reshade::api::resource_view rtv0 = {render.bound_rtv0};
      render.rebinding = true;
      cmd_list->bind_render_targets_and_depth_stencil(1, &rtv0, reshade::api::resource_view{render.bound_dsv});
      render.rebinding = false;
      render.bound_rtv1 = 0;
      render.bound_rtv_count = 1;
      render.stats.rtv1_unbind_blended++;
      LogOnce(OneShot::kMvBlended, "blended main-pass draw: RTV1 unbound (RT0 blending enabled)");
    }
  } else if (render.bound_rtv1 != mv_target.rtv.handle) {
    LogOnce(OneShot::kMvRtvCount, "main pass first seen with {} render target(s) bound; RTV1 replaced by the motion vector target", render.bound_rtv_count);
    const std::array<reshade::api::resource_view, 2> targets = {reshade::api::resource_view{render.bound_rtv0}, mv_target.rtv};
    render.rebinding = true;
    cmd_list->bind_render_targets_and_depth_stencil(2, targets.data(), reshade::api::resource_view{render.bound_dsv});
    render.rebinding = false;
    render.bound_rtv1 = mv_target.rtv.handle;
    render.bound_rtv_count = 2;
    render.stats.rtv1_rebinds++;
    LogOnce(OneShot::kMvRtv1, "motion vector target bound at RTV1 ({:#x})", mv_target.rtv.handle);
  }

  // Ground truth from the native context: the first and 100th main-pass draw of the frame (game binds go through ReShade's tracking, ours may not).
  const uint32_t draw_index = (blended ? UINT32_MAX : render.stats.main_pass_draws++);
  if ((draw_index == 0 || draw_index == 99) && device->get_api() == reshade::api::device_api::d3d11) {
    auto* context = reinterpret_cast<ID3D11DeviceContext*>(cmd_list->get_native());
    std::array<ID3D11RenderTargetView*, D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT> bound = {};
    ID3D11DepthStencilView* bound_dsv = nullptr;
    context->OMGetRenderTargets(static_cast<UINT>(bound.size()), bound.data(), &bound_dsv);
    uint32_t bound_count = 0;
    for (ID3D11RenderTargetView* view : bound) {
      if (view != nullptr) {
        bound_count++;
        view->Release();
      }
    }
    if (bound_dsv != nullptr) bound_dsv->Release();
    const bool slot1_is_mv = reinterpret_cast<uint64_t>(bound[1]) == mv_target.rtv.handle;
    render.stats.rtv1_verified += slot1_is_mv;
    const OneShot which = (draw_index == 0 ? OneShot::kMvVerifyFirst : OneShot::kMvVerifyLater);
    LogOnce(which, "native OMGetRenderTargets at main-pass draw {}: {} RTV(s) bound, slot 1 is the motion vector target: {}", draw_index, bound_count, slot1_is_mv);
  }

  if (first_in_frame || render.vs_t2_dirty) {
    const reshade::api::resource_view prev_matrix_map = PrevMatrixMapView();
    if (prev_matrix_map.handle != 0) {
      cmd_list->push_descriptors(reshade::api::shader_stage::vertex, reshade::api::pipeline_layout{0u}, 0u,
                                 reshade::api::descriptor_table_update{
                                     .binding = PREV_MATRIX_MAP_SLOT,
                                     .count = 1u,
                                     .type = reshade::api::descriptor_type::shader_resource_view,
                                     .descriptors = &prev_matrix_map,
                                 });
      render.stats.t2_pushes++;
      LogOnce(OneShot::kMvT2, "previous matrix map pushed at VS t{} ({:#x})", PREV_MATRIX_MAP_SLOT, prev_matrix_map.handle);
    }
    render.vs_t2_dirty = false;
  }
}

}  // namespace internal

inline bool OnDraw(reshade::api::command_list* cmd_list, uint32_t, uint32_t, uint32_t, uint32_t) {
  deadrising_upscale::OnDraw(cmd_list);
  GpuFrameBoundaryOnDraw(cmd_list);
  internal::NoteDepthDraw(cmd_list);
  internal::HandleDraw(cmd_list);
  internal::HandleMainPassDraw(cmd_list);
  return false;
}

inline bool OnDrawIndexed(reshade::api::command_list* cmd_list, uint32_t, uint32_t, uint32_t, int32_t, uint32_t) {
  deadrising_upscale::OnDraw(cmd_list);
  GpuFrameBoundaryOnDraw(cmd_list);
  internal::NoteDepthDraw(cmd_list);
  internal::HandleDraw(cmd_list);
  internal::HandleMainPassDraw(cmd_list);
  return false;
}

}  // namespace deadrising_mv
