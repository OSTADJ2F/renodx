/*
 * Copyright (C) 2026 Carlos Lopez
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include <embed/shaders.h>
#include <include/reshade.hpp>

#include <d3d11.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <format>
#include <span>
#include <utility>

#include "../../utils/render.hpp"
#include "./mv_targets.hpp"

// Final motion vector texture. Runs once per frame after the scene depth resolve draw (PS 0x074A7CBC, which the post chain issues
// both indoors and outdoors, unlike the bloom composite): a full-screen pass copies the main pass's MV RT (RG16F, back buffer size)
// and replaces its "not written" sentinel with the camera motion reprojected from the scene depth. A camera reset (or no previous
// camera) writes zero vectors and raises the per-frame reset flag. The debug view is a second pass over the final copy draw
// (PS 0xEF8F5A21, last occurrence in the frame) that draws this texture into the game's output.
namespace deadrising_mv {

namespace internal {

constexpr uint32_t FINAL_COPY_FRAME_DRAWS_MIN = 2;  // the first 0xEF8F5A21 draw of a frame is the scene copy, the last one the final copy
constexpr uint32_t MAX_RESET_LOG_LINES = 32;
constexpr auto DEPTH_VIEW_FORMAT = reshade::api::format::r32_float;

using Matrix4 = std::array<float, 16>;

struct FillState {
  reshade::api::device* device;
  uint32_t width;
  uint32_t height;
  reshade::api::resource final_resource;
  reshade::api::resource_view final_rtv;
  reshade::api::resource_view final_srv;
  uint64_t motion_resource;  // MV RT the SRV below was created for
  reshade::api::resource_view motion_srv;
  uint64_t depth_resource;
  reshade::api::resource_view depth_srv;
  renodx::utils::render::RenderPass pass;
  bool pass_dirty;
  // Pushed as b0: inverse view-proj, previous view-proj (both row-major), then reset, width, height, has_depth.
  std::array<float, 36> constants;
  uint64_t valid_frame;  // frame whose final MV texture was written
  bool reset_frame;
  uint32_t reset_log_lines;
  uint64_t attempt_frame;  // frame the fill was last attempted on (once per frame)
  uint64_t copy_draw_frame;
  uint32_t copy_draws;
  renodx::utils::render::RenderPass debug_pass;
  uint64_t debug_rtv;
  uint64_t debug_srv;
  std::array<float, 4> debug_constants;
};
inline FillState fill;

// out = inverse(in) for a row-major 4x4 matrix (Gauss-Jordan in double); false when singular.
inline bool InvertMatrix(const Matrix4& in, Matrix4* out) {
  std::array<std::array<double, 8>, 4> work = {};
  for (uint32_t row = 0; row < 4; row++) {
    for (uint32_t col = 0; col < 4; col++) {
      work[row][col] = in[row * 4 + col];
      work[row][4 + col] = (row == col ? 1.0 : 0.0);
    }
  }
  for (uint32_t col = 0; col < 4; col++) {
    uint32_t pivot = col;
    for (uint32_t row = col + 1; row < 4; row++) {
      if (std::fabs(work[row][col]) > std::fabs(work[pivot][col])) pivot = row;
    }
    if (!(std::fabs(work[pivot][col]) > 1e-30)) return false;
    std::swap(work[col], work[pivot]);
    const double scale = 1.0 / work[col][col];
    for (double& value : work[col]) value *= scale;
    for (uint32_t row = 0; row < 4; row++) {
      if (row == col) continue;
      const double factor = work[row][col];
      for (uint32_t k = 0; k < 8; k++) work[row][k] -= factor * work[col][k];
    }
  }
  for (uint32_t row = 0; row < 4; row++) {
    for (uint32_t col = 0; col < 4; col++) (*out)[row * 4 + col] = static_cast<float>(work[row][4 + col]);
  }
  return true;
}

// Applies a row-major matrix to (x, y, z, 1) and divides by w.
inline std::array<float, 4> Transform(const Matrix4& matrix, const std::array<float, 3>& point) {
  std::array<float, 4> result = {};
  for (uint32_t row = 0; row < 4; row++) {
    result[row] = matrix[row * 4] * point[0] + matrix[row * 4 + 1] * point[1] + matrix[row * 4 + 2] * point[2] + matrix[row * 4 + 3];
  }
  return {result[0] / result[3], result[1] / result[3], result[2] / result[3], result[3]};
}

// One-shot CPU check of the inverse the shader uses, on points inside the frustum: NDC points (z 0.5, 0.9, 0.99) are unprojected and
// projected back (error in NDC), and the unprojected world points are projected and unprojected again (relative world error).
// Points far outside the frustum would only measure float32 conditioning (the camera matrix has a huge translation and a condition number around 6e7).
inline void LogRoundTrip(const Matrix4& view_proj, const Matrix4& inverse) {
  constexpr std::array<std::array<float, 3>, 3> NDC_POINTS = {{{0.5f, -0.4f, 0.5f}, {-0.7f, 0.6f, 0.9f}, {0.1f, 0.2f, 0.99f}}};
  float ndc_error = 0.f;
  float world_error = 0.f;
  for (const auto& ndc : NDC_POINTS) {
    const auto world = Transform(inverse, ndc);
    const auto back = Transform(view_proj, {world[0], world[1], world[2]});
    ndc_error = std::max({ndc_error, std::fabs(back[0] - ndc[0]), std::fabs(back[1] - ndc[1]), std::fabs(back[2] - ndc[2])});
    const auto again = Transform(inverse, {back[0], back[1], back[2]});
    const float scale = std::max(1.f, std::hypot(world[0], world[1], world[2]));
    world_error = std::max(world_error, std::hypot(again[0] - world[0], again[1] - world[1], again[2] - world[2]) / scale);
  }
  LogOnce(OneShot::kMvFillMath, "fill math CPU round trip, 3 in-frustum points (NDC z 0.5/0.9/0.99): max NDC error {:.3g}, max relative world error {:.3g}", ndc_error, world_error);
}

inline void DestroyFillTextures(reshade::api::device* device) {
  fill.pass.DestroyAll(device);
  fill.pass = {};
  fill.debug_pass.DestroyAll(device);
  for (const reshade::api::resource_view view : {fill.final_rtv, fill.final_srv, fill.motion_srv, fill.depth_srv}) {
    if (view.handle != 0) device->destroy_resource_view(view);
  }
  if (fill.final_resource.handle != 0) device->destroy_resource(fill.final_resource);
  fill = {};
  final_mv_resource = 0;
  final_mv_frame = 0;
}

}  // namespace internal

// True for the frame whose final MV texture was a reset (camera jump or no previous camera): temporal consumers must drop their history.
inline bool MvResetThisFrame() {
  return internal::fill.valid_frame == internal::render.frame && internal::fill.reset_frame;
}

// The final MV texture's SRV once it was written this frame; a null handle otherwise.
inline reshade::api::resource_view FinalMvView() {
  return (internal::fill.valid_frame == internal::render.frame ? internal::fill.final_srv : reshade::api::resource_view{0});
}

// The scene depth SRV the fill used (r32_float, screen size once the upscale stretched it); a null handle when this frame's fill had no depth.
inline reshade::api::resource_view FinalDepthView() {
  return (internal::fill.valid_frame == internal::render.frame ? internal::fill.depth_srv : reshade::api::resource_view{0});
}

// Runs the fill pass (call after the depth resolve draw, once per frame; later calls in the frame do nothing). Returns true when the final MV texture holds this frame's vectors.
inline bool RunFill(reshade::api::command_list* cmd_list) {
  using namespace internal;
  if (!capture_active.load(std::memory_order_relaxed) || !OnRenderThread() || fill.attempt_frame == render.frame) return false;
  // Ablation modes without the fill pass.
  const CaptureMode mode = capture_mode.load(std::memory_order_relaxed);
  if (mode == CaptureMode::kNoFill || mode == CaptureMode::kNoRtv1 || mode == CaptureMode::kCaptureOnly) return false;
  reshade::api::device* device = cmd_list->get_device();
  if (device->get_api() != reshade::api::device_api::d3d11) return false;
  if (mv_target.failed || mv_target.device != device || mv_target.resource.handle == 0 || render.main_pass_frame != render.frame) {
    LogOnce(OneShot::kMvFillSkipped, "fill pass skipped: no main pass this frame or no MV target (frame {})", render.frame);
    return false;
  }
  fill.attempt_frame = render.frame;

  if (fill.device != device || fill.width != mv_target.width || fill.height != mv_target.height) {
    if (fill.device != nullptr) DestroyFillTextures(fill.device);
    const auto format = MV_FORMAT;
    fill.device = device;
    fill.width = mv_target.width;
    fill.height = mv_target.height;
    const bool created =
        device->create_resource(reshade::api::resource_desc(fill.width, fill.height, 1, 1, format, 1, reshade::api::memory_heap::gpu_only,
                                                            reshade::api::resource_usage::render_target | reshade::api::resource_usage::shader_resource),
                                nullptr, reshade::api::resource_usage::shader_resource, &fill.final_resource)
        && device->create_resource_view(fill.final_resource, reshade::api::resource_usage::render_target, reshade::api::resource_view_desc(format), &fill.final_rtv)
        && device->create_resource_view(fill.final_resource, reshade::api::resource_usage::shader_resource, reshade::api::resource_view_desc(format), &fill.final_srv);
    if (!created) {
      const uint32_t width = fill.width;
      const uint32_t height = fill.height;
      DestroyFillTextures(device);
      LogOnce(OneShot::kMvFillFailed, "final MV texture creation failed at {}x{}", width, height);
      return false;
    }
    final_mv_resource = fill.final_resource.handle;
    fill.pass_dirty = true;
    LogOnce(OneShot::kMvFillCreated, "final MV texture created: format r16g16_float, {}x{} (scene depth candidate {:#x}, format r32_float {}x{})", fill.width, fill.height,
            depth_source.resource, depth_source.width, depth_source.height);
  }

  if (fill.motion_resource != mv_target.resource.handle) {
    if (fill.motion_srv.handle != 0) device->destroy_resource_view(fill.motion_srv);
    fill.motion_resource = mv_target.resource.handle;
    fill.motion_srv = {0};
    if (!device->create_resource_view(mv_target.resource, reshade::api::resource_usage::shader_resource, reshade::api::resource_view_desc(MV_FORMAT), &fill.motion_srv)) {
      LogOnce(OneShot::kMvFillFailed, "MV target shader resource view creation failed");
      return false;
    }
    fill.pass_dirty = true;
  }

  const bool has_depth = depth_source.resource != 0 && depth_source.width == fill.width && depth_source.height == fill.height;
  const uint64_t wanted_depth = (has_depth ? depth_source.resource : 0);
  if (fill.depth_resource != wanted_depth) {
    if (fill.depth_srv.handle != 0) device->destroy_resource_view(fill.depth_srv);
    fill.depth_resource = wanted_depth;
    fill.depth_srv = {0};
    if (wanted_depth != 0 && !device->create_resource_view(reshade::api::resource{wanted_depth}, reshade::api::resource_usage::shader_resource,
                                                           reshade::api::resource_view_desc(DEPTH_VIEW_FORMAT), &fill.depth_srv)) {
      LogOnce(OneShot::kMvFillFailed, "scene depth shader resource view creation failed (resource {:#x})", wanted_depth);
    }
    fill.pass_dirty = true;
  }
  const bool depth_ready = fill.depth_srv.handle != 0;
  if (!depth_ready) LogOnce(OneShot::kMvFillNoDepth, "no usable scene depth yet: sentinel pixels get zero vectors until it is found");

  if (fill.pass_dirty) {
    fill.pass.DestroyAll(device);
    fill.pass = {};
    // t1 falls back to the MV view when no depth exists; the shader ignores it then (params.w = 0).
    fill.pass.shader_resource_slots.views = {fill.motion_srv, (depth_ready ? fill.depth_srv : fill.motion_srv)};
    fill.pass.render_target_slots.views = {fill.final_rtv};
    fill.pass.pipeline_subobjects.vertex_shader = __swap_chain_proxy_vertex_shader_dx11;
    fill.pass.pipeline_subobjects.pixel_shader = __mv_fill;
    fill.pass.pipeline_subobjects.render_target_formats = {MV_FORMAT};
    fill.pass.auto_generate_render_target_formats = false;
    fill.pass.push_constants[{.slot = 0u, .space = 0u}] = std::span<const float>(fill.constants);
    fill.pass_dirty = false;
  }

  // Camera. CameraReset() measures the jump on demand; no previous camera counts as a reset too.
  const float* current_camera = CurViewProj();
  const float* previous_camera = PrevViewProj();
  const bool jumped = CameraReset();
  const char* reset_reason = (jumped ? "camera jump" : nullptr);
  Matrix4 inverse = {};
  Matrix4 current = {};
  if (current_camera == nullptr || previous_camera == nullptr) {
    reset_reason = "no previous camera";
  } else {
    std::copy_n(current_camera, 16, current.begin());
    if (!InvertMatrix(current, &inverse)) {
      reset_reason = "singular view-projection";
    } else {
      LogRoundTrip(current, inverse);
    }
  }
  const bool reset = reset_reason != nullptr;
  if (reset && fill.reset_log_lines < MAX_RESET_LOG_LINES) {
    fill.reset_log_lines++;
    reshade::log::message(reshade::log::level::info,
                          std::format("deadrising: mv reset frame {} ({}; camera delta {:.4g}, angle {:.4g} deg; line {}/{})", render.frame, reset_reason, render.camera_delta,
                                      render.camera_angle, fill.reset_log_lines, MAX_RESET_LOG_LINES)
                              .c_str());
  }

  fill.constants = {};
  if (!reset) {
    std::copy(inverse.begin(), inverse.end(), fill.constants.begin());
    std::copy_n(previous_camera, 16, fill.constants.begin() + 16);
  }
  fill.constants[32] = (reset ? 1.f : 0.f);
  // With render scaling the scene (and its motion vectors) fill the top-left R rectangle: uv is relative to it, so the shader gets R (S when not scaling).
  const deadrising_upscale::RenderSize render_size = deadrising_upscale::CurrentRenderSize();
  fill.constants[33] = static_cast<float>(render_size.width);
  fill.constants[34] = static_cast<float>(render_size.height);
  fill.constants[35] = (depth_ready ? 1.f : 0.f);

  // The pass restores the snapshot-tracked state itself; the fixed-function states are put back natively as well.
  auto* context = reinterpret_cast<ID3D11DeviceContext*>(cmd_list->get_native());
  ID3D11BlendState* blend_state = nullptr;
  std::array<FLOAT, 4> blend_factor = {};
  UINT sample_mask = 0;
  ID3D11DepthStencilState* depth_stencil_state = nullptr;
  UINT stencil_ref = 0;
  ID3D11RasterizerState* rasterizer_state = nullptr;
  context->OMGetBlendState(&blend_state, blend_factor.data(), &sample_mask);
  context->OMGetDepthStencilState(&depth_stencil_state, &stencil_ref);
  context->RSGetState(&rasterizer_state);

  const bool rendered = fill.pass.Render(cmd_list);

  context->OMSetBlendState(blend_state, blend_factor.data(), sample_mask);
  context->OMSetDepthStencilState(depth_stencil_state, stencil_ref);
  context->RSSetState(rasterizer_state);
  if (blend_state != nullptr) blend_state->Release();
  if (depth_stencil_state != nullptr) depth_stencil_state->Release();
  if (rasterizer_state != nullptr) rasterizer_state->Release();

  if (!rendered) {
    LogOnce(OneShot::kMvFillFailed, "fill pass render failed (frame {})", render.frame);
    return false;
  }
  fill.valid_frame = render.frame;
  final_mv_frame = render.frame;
  fill.reset_frame = reset;
  return true;
}

// Drawn event of PS 0xEF8F5A21: the last such draw of the frame is the final copy into the game's output; the debug view (1 vectors, 2 magnitude) replaces it there.
inline void OnFinalCopyDrawn(reshade::api::command_list* cmd_list, uint32_t view_mode) {
  using namespace internal;
  if (!capture_active.load(std::memory_order_relaxed) || !OnRenderThread()) return;
  if (fill.copy_draw_frame != render.frame) {
    fill.copy_draw_frame = render.frame;
    fill.copy_draws = 0;
  }
  fill.copy_draws++;
  const reshade::api::resource_view source = FinalMvView();
  if (view_mode == 0 || source.handle == 0 || fill.copy_draws < FINAL_COPY_FRAME_DRAWS_MIN) return;

  reshade::api::device* device = cmd_list->get_device();
  const reshade::api::resource_view target = renodx::utils::state::GetRenderTarget(cmd_list, 0);
  if (target.handle == 0) return;
  const reshade::api::resource_desc target_desc = device->get_resource_desc(device->get_resource_from_view(target));
  if (target_desc.texture.width != fill.width || target_desc.texture.height != fill.height) return;

  if (fill.debug_rtv != target.handle || fill.debug_srv != source.handle) {
    fill.debug_pass.DestroyAll(device);
    fill.debug_pass = {};
    fill.debug_pass.shader_resource_slots.views = {source};
    fill.debug_pass.render_target_slots.views = {target};
    fill.debug_pass.pipeline_subobjects.vertex_shader = __swap_chain_proxy_vertex_shader_dx11;
    fill.debug_pass.pipeline_subobjects.pixel_shader = __mv_debug;
    fill.debug_pass.push_constants[{.slot = 0u, .space = 0u}] = std::span<const float>(fill.debug_constants);
    fill.debug_rtv = target.handle;
    fill.debug_srv = source.handle;
  }
  fill.debug_constants = {static_cast<float>(view_mode), static_cast<float>(fill.width), static_cast<float>(fill.height), 0.f};

  auto* context = reinterpret_cast<ID3D11DeviceContext*>(cmd_list->get_native());
  ID3D11BlendState* blend_state = nullptr;
  std::array<FLOAT, 4> blend_factor = {};
  UINT sample_mask = 0;
  ID3D11DepthStencilState* depth_stencil_state = nullptr;
  UINT stencil_ref = 0;
  ID3D11RasterizerState* rasterizer_state = nullptr;
  context->OMGetBlendState(&blend_state, blend_factor.data(), &sample_mask);
  context->OMGetDepthStencilState(&depth_stencil_state, &stencil_ref);
  context->RSGetState(&rasterizer_state);
  const bool rendered = fill.debug_pass.Render(cmd_list);
  context->OMSetBlendState(blend_state, blend_factor.data(), sample_mask);
  context->OMSetDepthStencilState(depth_stencil_state, stencil_ref);
  context->RSSetState(rasterizer_state);
  if (blend_state != nullptr) blend_state->Release();
  if (depth_stencil_state != nullptr) depth_stencil_state->Release();
  if (rasterizer_state != nullptr) rasterizer_state->Release();
  if (rendered) {
    LogOnce(OneShot::kMvDebugDrawn, "debug view drawn into the final copy target {:#x} (frame {})", target.handle, render.frame);
  } else {
    LogOnce(OneShot::kMvDebugFailed, "debug view pass failed");
  }
}

inline void OnFillDestroyDevice(reshade::api::device* device) {
  if (internal::fill.device != device) return;
  internal::DestroyFillTextures(device);
}

}  // namespace deadrising_mv
