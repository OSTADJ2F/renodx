/*
 * Copyright (C) 2026 Carlos Lopez
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include <embed/shaders.h>
#include <include/reshade.hpp>

#include <d3d11.h>
#include <windows.h>

#include <algorithm>
#include <atomic>
#include <array>
#include <cmath>
#include <cstdint>
#include <format>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "../../utils/render.hpp"
#include "./mv_fill.hpp"
#include "./upscale_post.hpp"

// Per-object motion blur after Jimenez (SIGGRAPH 2014). Runs before the first scene copy draw of the post chain (PS 0xEF8F5A21), which
// is before bloom: the game's scene color (t0 of that draw) is blurred through five passes (prep: velocity + linear depth, tile max
// horizontal / vertical, 3x3 neighbor max, reconstruct) and copied back into the same resource. The final MV texture is in uv units of
// the render rectangle (prev_uv - cur_uv); the scene and the stretched depth are screen size, the MVs stay in the top-left render rectangle.
namespace deadrising_motion_blur {

// Slider values already scaled: exposure_seconds is the shutter time in seconds; object and camera are 0..1.
struct Params {
  bool enabled;
  float exposure_seconds;
  float object;
  float camera;
  uint32_t samples_per_side;
};

namespace internal {

constexpr float MAX_RADIUS_FRACTION = 0.04f;
constexpr float SOFT_DEPTH_EXTENT = 0.02f;
constexpr auto VELOCITY_FORMAT = reshade::api::format::r16g16_float;
constexpr auto DEPTH_FORMAT = reshade::api::format::r32_float;
constexpr size_t CONSTANT_COUNT = 48;
constexpr double MIN_FRAME_SECONDS = 1.0 / 1000.0;
constexpr double MAX_FRAME_SECONDS = 1.0 / 10.0;
constexpr double MAX_GAP_SECONDS = 0.25;
constexpr float MAX_SHUTTER_MULTIPLIER = 4.f;

enum Pass : size_t { kPrep, kTileMaxH, kTileMaxV, kNeighborMax, kReconstruct, kPassCount };

enum class SkipReason : uint8_t { kNone, kNotD3d11, kNoMv, kNoDepth, kNoCamera, kNoScene, kBadScene, kSizeMismatch, kTexturesFailed, kPassFailed };

struct Texture {
  reshade::api::resource resource;
  reshade::api::resource_view rtv;
  reshade::api::resource_view srv;
};

struct BlurState {
  reshade::api::device* device;
  uint32_t width;
  uint32_t height;
  uint32_t tile_radius;
  reshade::api::format scene_format;
  Texture velocity;
  Texture depth;
  Texture tile_horizontal;
  Texture tile_vertical;
  Texture neighbor_max;
  Texture output;
  std::array<renodx::utils::render::RenderPass, kPassCount> passes;
  uint64_t built_scene;
  uint64_t built_motion;
  uint64_t built_depth;
  std::array<float, CONSTANT_COUNT> constants;
  uint64_t attempt_frame;
  int64_t last_run_ticks;
  SkipReason last_skip;
  bool hook_logged;
  bool first_run_logged;
};
inline BlurState state;
// QPC ticks of the last hook result (run or skip); outside state so a rebuild of the textures does not clear it.
inline std::atomic<int64_t> last_result_ticks = 0;
constexpr double STATUS_STALE_SECONDS = 0.5;

inline bool ResultIsFresh() {
  const int64_t result_ticks = last_result_ticks.load(std::memory_order_relaxed);
  if (result_ticks == 0) return false;
  LARGE_INTEGER ticks_now = {};
  LARGE_INTEGER ticks_per_second = {};
  QueryPerformanceCounter(&ticks_now);
  QueryPerformanceFrequency(&ticks_per_second);
  return static_cast<double>(ticks_now.QuadPart - result_ticks) / static_cast<double>(ticks_per_second.QuadPart) <= STATUS_STALE_SECONDS;
}

inline void Log(reshade::log::level level, const std::string& text) {
  reshade::log::message(level, ("deadrising: motion blur " + text).c_str());
}

inline void LogSkip(SkipReason reason) {
  LARGE_INTEGER ticks_now = {};
  QueryPerformanceCounter(&ticks_now);
  last_result_ticks.store(ticks_now.QuadPart, std::memory_order_relaxed);
  if (reason == state.last_skip) return;
  state.last_skip = reason;
  constexpr std::array<const char*, 10> TEXT = {"running",
                                                "not D3D11",
                                                "no final motion vectors this frame",
                                                "no scene depth this frame",
                                                "no usable camera (reset or missing matrices)",
                                                "t0 of the scene copy draw is not bound",
                                                "scene t0 is not a single-sample 2D texture",
                                                "scene size differs from the motion vector target",
                                                "texture creation failed",
                                                "a pass failed"};
  Log(reshade::log::level::info, std::format("skipped: {}", TEXT[static_cast<size_t>(reason)]));
}

inline void DestroyTexture(reshade::api::device* device, Texture* texture) {
  for (const reshade::api::resource_view view : {texture->rtv, texture->srv}) {
    if (view.handle != 0) device->destroy_resource_view(view);
  }
  if (texture->resource.handle != 0) device->destroy_resource(texture->resource);
  *texture = {};
}

inline bool CreateTexture(reshade::api::device* device, uint32_t width, uint32_t height, reshade::api::format resource_format, reshade::api::format view_format,
                          reshade::api::resource_usage extra_usage, Texture* texture) {
  const bool created =
      device->create_resource(reshade::api::resource_desc(width, height, 1, 1, resource_format, 1, reshade::api::memory_heap::gpu_only,
                                                          reshade::api::resource_usage::render_target | reshade::api::resource_usage::shader_resource | extra_usage),
                              nullptr, reshade::api::resource_usage::shader_resource, &texture->resource)
      && device->create_resource_view(texture->resource, reshade::api::resource_usage::render_target, reshade::api::resource_view_desc(view_format), &texture->rtv)
      && device->create_resource_view(texture->resource, reshade::api::resource_usage::shader_resource, reshade::api::resource_view_desc(view_format), &texture->srv);
  if (!created) DestroyTexture(device, texture);
  return created;
}

inline void DestroyState(reshade::api::device* device) {
  for (auto& pass : state.passes) pass.DestroyAll(device);
  for (Texture* texture : {&state.velocity, &state.depth, &state.tile_horizontal, &state.tile_vertical, &state.neighbor_max, &state.output}) {
    DestroyTexture(device, texture);
  }
  state = {};
}

}  // namespace internal

inline bool StatusActive() { return internal::ResultIsFresh() && internal::state.last_skip == internal::SkipReason::kNone; }

// Plain-words status for the settings panel, from the last run's skip state.
inline const char* StatusText() {
  constexpr std::array<const char*, 10> TEXT = {"Active",
                                                "Inactive: only works with DirectX 11",
                                                "Inactive: set Anti-Aliasing (MSAA) to Off in the game's options",
                                                "Inactive: waiting for scene depth",
                                                "Inactive: waiting for a usable camera (scene change or cutscene)",
                                                "Inactive: waiting for the scene image",
                                                "Inactive: the scene image is not a plain texture (try turning off MSAA)",
                                                "Inactive: waiting for the resolution to settle",
                                                "Inactive: could not allocate video memory",
                                                "Inactive: a blur pass failed (see the ReShade log)"};
  if (!internal::ResultIsFresh()) return "Waiting for gameplay";
  return TEXT[static_cast<size_t>(internal::state.last_skip)];
}

// Call from the on_draw of PS 0xEF8F5A21 (before the draw executes). Blurs the first such draw's t0 in place once per frame.
inline void OnSceneCopyDraw(reshade::api::command_list* cmd_list, const Params& params) {
  using namespace internal;
  using deadrising_mv::internal::render;
  if (!std::exchange(state.hook_logged, true)) Log(reshade::log::level::info, std::format("hook 0xEF8F5A21 seen (enabled {})", params.enabled));
  if (!params.enabled || !deadrising_mv::internal::OnRenderThread() || state.attempt_frame == render.frame) return;
  state.attempt_frame = render.frame;
  if (!deadrising_mv::internal::capture_active.load(std::memory_order_relaxed)) {
    LogSkip(SkipReason::kNoMv);
    return;
  }

  // Frame-rate independence: the MVs are per-frame displacement, so the shutter multiplier is exposure / frame time. The first run, or one
  // after a long gap (menu, loading, blur disabled), has no valid MV span and gets no blur.
  LARGE_INTEGER ticks_now = {};
  LARGE_INTEGER ticks_per_second = {};
  QueryPerformanceCounter(&ticks_now);
  QueryPerformanceFrequency(&ticks_per_second);
  const double frame_seconds = (state.last_run_ticks != 0 ? static_cast<double>(ticks_now.QuadPart - state.last_run_ticks) / static_cast<double>(ticks_per_second.QuadPart) : 0.0);
  state.last_run_ticks = ticks_now.QuadPart;
  float shutter_multiplier = 0.f;
  if (frame_seconds > 0.0 && frame_seconds <= MAX_GAP_SECONDS) {
    const double clamped_seconds = std::clamp(frame_seconds, MIN_FRAME_SECONDS, MAX_FRAME_SECONDS);
    shutter_multiplier = std::min(static_cast<float>(params.exposure_seconds / clamped_seconds), MAX_SHUTTER_MULTIPLIER);
  }

  reshade::api::device* device = cmd_list->get_device();
  if (device->get_api() != reshade::api::device_api::d3d11) {
    LogSkip(SkipReason::kNotD3d11);
    return;
  }
  const reshade::api::resource_view motion_srv = deadrising_mv::FinalMvView();
  if (motion_srv.handle == 0) {
    LogSkip(SkipReason::kNoMv);
    return;
  }
  const reshade::api::resource_view depth_srv = deadrising_mv::FinalDepthView();
  if (depth_srv.handle == 0) {
    LogSkip(SkipReason::kNoDepth);
    return;
  }

  // Camera: current inverse and previous view-projection, as in the MV fill. A reset frame (or no camera) zeroes the velocity.
  const bool reset = deadrising_mv::MvResetThisFrame();
  const float* current_camera = deadrising_mv::CurViewProj();
  const float* previous_camera = deadrising_mv::PrevViewProj();
  deadrising_mv::internal::Matrix4 inverse = {};
  if (current_camera == nullptr || previous_camera == nullptr) {
    LogSkip(SkipReason::kNoCamera);
    return;
  }
  deadrising_mv::internal::Matrix4 current = {};
  std::copy_n(current_camera, 16, current.begin());
  if (!deadrising_mv::internal::InvertMatrix(current, &inverse)) {
    LogSkip(SkipReason::kNoCamera);
    return;
  }

  const reshade::api::resource_view scene_srv =
      renodx::utils::state::GetBoundResourceView(cmd_list, reshade::api::shader_stage::pixel, reshade::api::descriptor_type::shader_resource_view, 0u);
  if (scene_srv.handle == 0) {
    LogSkip(SkipReason::kNoScene);
    return;
  }
  const reshade::api::resource scene_resource = device->get_resource_from_view(scene_srv);
  const reshade::api::resource_desc scene_desc = device->get_resource_desc(scene_resource);
  if (scene_desc.type != reshade::api::resource_type::texture_2d || scene_desc.texture.samples != 1) {
    LogSkip(SkipReason::kBadScene);
    return;
  }
  const uint32_t width = deadrising_mv::internal::mv_target.width;
  const uint32_t height = deadrising_mv::internal::mv_target.height;
  if (scene_desc.texture.width != width || scene_desc.texture.height != height) {
    LogSkip(SkipReason::kSizeMismatch);
    return;
  }
  const uint32_t tile_radius = std::max(2u, static_cast<uint32_t>(std::lround(MAX_RADIUS_FRACTION * static_cast<float>(height))));
  const uint32_t tile_width = (width + tile_radius - 1) / tile_radius;
  const uint32_t tile_height = (height + tile_radius - 1) / tile_radius;
  if (state.device != device || state.width != width || state.height != height || state.tile_radius != tile_radius || state.scene_format != scene_desc.texture.format) {
    if (state.device != nullptr) DestroyState(state.device);
    state.device = device;
    state.width = width;
    state.height = height;
    state.tile_radius = tile_radius;
    state.scene_format = scene_desc.texture.format;
    const reshade::api::format scene_view_format = deadrising_upscale::internal::ViewFormat(scene_desc.texture.format);
    const bool created = CreateTexture(device, width, height, VELOCITY_FORMAT, VELOCITY_FORMAT, reshade::api::resource_usage{}, &state.velocity)
                         && CreateTexture(device, width, height, DEPTH_FORMAT, DEPTH_FORMAT, reshade::api::resource_usage{}, &state.depth)
                         && CreateTexture(device, tile_width, height, VELOCITY_FORMAT, VELOCITY_FORMAT, reshade::api::resource_usage{}, &state.tile_horizontal)
                         && CreateTexture(device, tile_width, tile_height, VELOCITY_FORMAT, VELOCITY_FORMAT, reshade::api::resource_usage{}, &state.tile_vertical)
                         && CreateTexture(device, tile_width, tile_height, VELOCITY_FORMAT, VELOCITY_FORMAT, reshade::api::resource_usage{}, &state.neighbor_max)
                         && CreateTexture(device, width, height, scene_desc.texture.format, scene_view_format, reshade::api::resource_usage::copy_source, &state.output);
    if (!created) {
      DestroyState(device);
      LogSkip(SkipReason::kTexturesFailed);
      return;
    }
    Log(reshade::log::level::info, std::format("temps created: scene t0 view {:#x} format {}, {}x{} velocity/depth, {}x{} tiles (K {} px)", scene_srv.handle,
                                              static_cast<uint32_t>(scene_desc.texture.format), width, height, tile_width, tile_height, tile_radius));
  }

  if (state.built_scene != scene_srv.handle || state.built_motion != motion_srv.handle || state.built_depth != depth_srv.handle) {
    const auto set_up = [device](renodx::utils::render::RenderPass* pass, std::vector<reshade::api::resource_view> inputs, std::vector<reshade::api::resource_view> targets,
                                 std::vector<reshade::api::format> formats, std::span<const uint8_t> pixel_shader) {
      pass->DestroyAll(device);
      *pass = {};
      pass->shader_resource_slots.views = std::move(inputs);
      pass->render_target_slots.views = std::move(targets);
      pass->sampler_descs = {
          reshade::api::sampler_desc{.filter = reshade::api::filter_mode::min_mag_mip_point,
                                     .address_u = reshade::api::texture_address_mode::clamp,
                                     .address_v = reshade::api::texture_address_mode::clamp,
                                     .address_w = reshade::api::texture_address_mode::clamp},
          reshade::api::sampler_desc{.filter = reshade::api::filter_mode::min_mag_mip_linear,
                                     .address_u = reshade::api::texture_address_mode::clamp,
                                     .address_v = reshade::api::texture_address_mode::clamp,
                                     .address_w = reshade::api::texture_address_mode::clamp},
      };
      pass->pipeline_subobjects.vertex_shader = __swap_chain_proxy_vertex_shader_dx11;
      pass->pipeline_subobjects.pixel_shader = pixel_shader;
      pass->pipeline_subobjects.render_target_formats = std::move(formats);
      pass->auto_generate_render_target_formats = false;
      pass->push_constants[{.slot = 0u, .space = 0u}] = std::span<const float>(state.constants);
    };
    set_up(&state.passes[kPrep], {motion_srv, depth_srv}, {state.velocity.rtv, state.depth.rtv}, {VELOCITY_FORMAT, DEPTH_FORMAT}, __mb_prep);
    set_up(&state.passes[kTileMaxH], {state.velocity.srv}, {state.tile_horizontal.rtv}, {VELOCITY_FORMAT}, __mb_tilemax_h);
    set_up(&state.passes[kTileMaxV], {state.tile_horizontal.srv}, {state.tile_vertical.rtv}, {VELOCITY_FORMAT}, __mb_tilemax_v);
    set_up(&state.passes[kNeighborMax], {state.tile_vertical.srv}, {state.neighbor_max.rtv}, {VELOCITY_FORMAT}, __mb_neighbormax);
    set_up(&state.passes[kReconstruct], {scene_srv, state.velocity.srv, state.depth.srv, state.neighbor_max.srv}, {state.output.rtv},
           {deadrising_upscale::internal::ViewFormat(scene_desc.texture.format)}, __mb_reconstruct);
    state.built_scene = scene_srv.handle;
    state.built_motion = motion_srv.handle;
    state.built_depth = depth_srv.handle;
  }

  // MVs sit in the top-left render rectangle; the stretched depth and the scene are screen size (depth is still in the rectangle if the upscale pass did not run).
  const deadrising_upscale::RenderSize screen = deadrising_upscale::CurrentScreenSize();
  const deadrising_upscale::RenderSize render_size = deadrising_upscale::CurrentRenderSize();
  const float motion_ratio = static_cast<float>(render_size.width) / static_cast<float>(screen.width);
  const bool depth_stretched = deadrising_upscale::internal::last_skip == deadrising_upscale::internal::SkipReason::kNone;
  const float fwidth = static_cast<float>(width);
  const float fheight = static_cast<float>(height);
  state.constants = {};
  if (!reset) {
    std::copy(inverse.begin(), inverse.end(), state.constants.begin());
    std::copy_n(previous_camera, 16, state.constants.begin() + 16);
  }
  state.constants[32] = fwidth;
  state.constants[33] = fheight;
  state.constants[34] = 1.f / fwidth;
  state.constants[35] = 1.f / fheight;
  state.constants[36] = motion_ratio;
  state.constants[37] = (reset ? 1.f : 0.f);
  state.constants[38] = 1.f;  // MVs are uv deltas: the shader's uv -> px conversion is already right
  state.constants[39] = (depth_stretched ? 1.f : motion_ratio);
  state.constants[40] = shutter_multiplier;
  state.constants[41] = params.object;
  state.constants[42] = params.camera;
  state.constants[43] = static_cast<float>(tile_radius);
  state.constants[44] = static_cast<float>(tile_radius);
  state.constants[45] = static_cast<float>(params.samples_per_side);
  state.constants[46] = SOFT_DEPTH_EXTENT;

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
  context->OMSetBlendState(nullptr, nullptr, 0xFFFFFFFFu);

  bool rendered = true;
  for (auto& pass : state.passes) {
    rendered = rendered && pass.Render(cmd_list);
  }
  if (rendered) cmd_list->copy_resource(state.output.resource, scene_resource);

  context->OMSetBlendState(blend_state, blend_factor.data(), sample_mask);
  context->OMSetDepthStencilState(depth_stencil_state, stencil_ref);
  context->RSSetState(rasterizer_state);
  if (blend_state != nullptr) blend_state->Release();
  if (depth_stencil_state != nullptr) depth_stencil_state->Release();
  if (rasterizer_state != nullptr) rasterizer_state->Release();

  if (!rendered) {
    LogSkip(SkipReason::kPassFailed);
    return;
  }
  LogSkip(SkipReason::kNone);
  if (!std::exchange(state.first_run_logged, true)) {
    Log(reshade::log::level::info, std::format("first run done (frame {}, reset {}, K {} px, {} samples per side)", render.frame, reset, tile_radius, params.samples_per_side));
  }
}

inline void OnMotionBlurDestroyDevice(reshade::api::device* device) {
  if (internal::state.device == device) internal::DestroyState(device);
}

}  // namespace deadrising_motion_blur
