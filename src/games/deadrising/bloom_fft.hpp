/*
 * Copyright (C) 2026 Carlos Lopez
 * SPDX-License-Identifier: MIT
 */

/*
 * FFT convolution bloom for Dead Rising, the "FFT" mode of the Bloom Type setting (ported from the Beyond Good and Evil 20th
 * Anniversary Edition mod). Runs before the bloom composite draw (PS 0xF45BE8CF, XfFilter PS_GlareFinal). The scene (t0, gamma 2.2)
 * is Karis-downsampled into linear light in the aspect-correct centre of a 1024x1024 working buffer, convolved with a procedural
 * point spread function through a 2D FFT, and the result is bound to t4 of the composite draw, whose shader blends it into the scene
 * in place of the game's bloom. The buffer texels hold two complex numbers, (R + iG) and (B + 0i); the kernel is real, so the real
 * and imaginary parts stay separate channels through the multiply.
 *
 * Passes (D3D11, all addon-owned textures except the scene):
 *   prefilter (PS) -> A, rows FFT A -> B (image rows only), columns FFT + kernel multiply + inverse FFT B -> A (image rows only),
 *   inverse rows FFT A -> B. B is the result.
 * The kernel spectrum (R32F) is cached and rebuilt only when the radius changes: kernel rows FFT -> B, kernel columns FFT -> K.
 */

#pragma once

#include <embed/shaders.h>
#include <include/reshade.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <format>
#include <mutex>
#include <shared_mutex>
#include <span>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

#include "../../utils/render.hpp"
#include "../../utils/state.hpp"

namespace deadrising_bloom_fft {

// Keep in sync with FFT_SIZE in fft_common.hlsli.
constexpr uint32_t FFT_SIZE = 1024u;
constexpr uint32_t FFT_THREADS = 512u;
constexpr auto COMPLEX_FORMAT = reshade::api::format::r32g32b32a32_float;
constexpr auto SPECTRUM_FORMAT = reshade::api::format::r32_float;
// Free pixel shader slot of the composite draw (it reads t0-t3); keep in sync with FftConvolved in 0xF45BE8CF.ps_5_0.hlsl.
constexpr uint32_t RESULT_SLOT = 4u;

// Kernel shape in working-buffer texels. The radius (0.5..2) scales the tail width r0 and moves the tail exponent from NARROW
// (steep falloff) to WIDE (heavy glare).
constexpr float RADIUS_MIN = 0.5f;
constexpr float RADIUS_MAX = 2.f;
// The scene fits this fraction of the buffer's longer side, so the glare tail has padding to spill into without wrapping.
constexpr float IMAGE_FIT_FRACTION = 0.75f;
constexpr float TAIL_SCALE_TEXELS = 6.f * IMAGE_FIT_FRACTION;
constexpr float TAIL_EXPONENT_NARROW = 2.f;
constexpr float TAIL_EXPONENT_WIDE = 1.3f;
constexpr float CORE_SIGMA_RATIO = 0.5f;
constexpr float GLARE_FRACTION = 0.5f;

enum class LogId : uint32_t {
  UNSUPPORTED_API,
  SCENE_INPUT,
  SCENE_INVALID,
  CHAIN_CREATED,
  CHAIN_FAILED,
  KERNEL_BUILT,
  PASS_FAILED,
  FIRST_DISPATCH,
};

struct Texture {
  reshade::api::resource resource = {0u};
  reshade::api::resource_view srv = {0u};
  reshade::api::resource_view uav = {0u};
  reshade::api::resource_view rtv = {0u};
};

struct FftState {
  std::shared_mutex mutex;
  reshade::api::device* device = nullptr;

  // Complex ping-pong buffers (a is also the prefilter target) and the cached kernel spectrum.
  Texture buffer_a;
  Texture buffer_b;
  Texture kernel_spectrum;
  float kernel_radius = -1.f;

  renodx::utils::render::RenderPass rows_pass;
  renodx::utils::render::RenderPass columns_pass;
  renodx::utils::render::RenderPass inverse_rows_pass;
  renodx::utils::render::RenderPass kernel_rows_pass;
  renodx::utils::render::RenderPass kernel_columns_pass;
  // Reads the game's scene view, so it is rebuilt when that view or its size changes.
  renodx::utils::render::RenderPass prefilter_pass;
  reshade::api::resource_view built_scene_srv = {0u};
  uint32_t scene_width = 0u;
  uint32_t scene_height = 0u;

  // Pushed to the passes: the scene rectangle in the working buffer (x, y, width, height texels), the prefilter's rectangle plus
  // scene size, and the kernel shape (r0, p, core sigma, glare fraction).
  std::array<float, 4> buffer_rect = {};
  std::array<float, 8> prefilter_constants = {};
  std::array<float, 4> kernel_params = {};

  bool result_bound = false;
};
inline FftState fft;

inline std::atomic<uint32_t> logged_messages = 0u;

inline void LogOnce(LogId id, reshade::log::level level, const std::string& message) {
  const uint32_t bit = 1u << static_cast<uint32_t>(id);
  if ((logged_messages.fetch_or(bit) & bit) != 0u) return;
  reshade::log::message(level, std::format("deadrising bloom fft: {}", message).c_str());
}

// Destroys the textures, views and passes. Caller holds the state mutex.
inline void DestroyChain(reshade::api::device* device) {
  for (auto* pass : {&fft.rows_pass, &fft.columns_pass, &fft.inverse_rows_pass, &fft.kernel_rows_pass, &fft.kernel_columns_pass,
                     &fft.prefilter_pass}) {
    pass->DestroyAll(device);
    *pass = {};
  }
  for (auto* texture : {&fft.buffer_a, &fft.buffer_b, &fft.kernel_spectrum}) {
    for (const auto view : {texture->srv, texture->uav, texture->rtv}) {
      if (view.handle != 0u) device->destroy_resource_view(view);
    }
    if (texture->resource.handle != 0u) device->destroy_resource(texture->resource);
    *texture = {};
  }
  fft.built_scene_srv = {0u};
  fft.scene_width = fft.scene_height = 0u;
  fft.kernel_radius = -1.f;
  fft.result_bound = false;
  fft.device = nullptr;
}

// Creates a FFT_SIZE x FFT_SIZE texture resting in the shader resource state, with an SRV, a UAV and optionally an RTV.
inline bool CreateTexture(reshade::api::device* device, reshade::api::format format, bool render_target, Texture* texture) {
  const auto usage = (render_target
                          ? (reshade::api::resource_usage::render_target | reshade::api::resource_usage::shader_resource
                             | reshade::api::resource_usage::unordered_access)
                          : (reshade::api::resource_usage::shader_resource | reshade::api::resource_usage::unordered_access));
  return device->create_resource(
             reshade::api::resource_desc(FFT_SIZE, FFT_SIZE, 1u, 1u, format, 1u, reshade::api::memory_heap::gpu_only, usage), nullptr,
             reshade::api::resource_usage::shader_resource, &texture->resource)
         && device->create_resource_view(
             texture->resource, reshade::api::resource_usage::shader_resource, reshade::api::resource_view_desc(format), &texture->srv)
         && device->create_resource_view(
             texture->resource, reshade::api::resource_usage::unordered_access, reshade::api::resource_view_desc(format), &texture->uav)
         && (!render_target
             || device->create_resource_view(
                 texture->resource, reshade::api::resource_usage::render_target, reshade::api::resource_view_desc(format), &texture->rtv));
}

// One thread group per line; `constants` (optional) is pushed as b0 and must outlive the pass.
inline void SetUpComputePass(
    renodx::utils::render::RenderPass* pass,
    std::span<const uint8_t> compute_shader,
    std::vector<reshade::api::resource_view> shader_resources,
    reshade::api::resource_view target,
    std::span<const float> constants,
    uint32_t group_count) {
  pass->pipeline_subobjects.compute_shader = compute_shader;
  pass->shader_resource_slots.views = std::move(shader_resources);
  pass->unordered_access_slots.views = {target};
  if (!constants.empty()) {
    pass->push_constants[{.slot = 0u, .space = 0u}] = constants;
  }
  pass->dispatch_group_counts = std::make_tuple(group_count, 1u, 1u);
}

// Runs the FFT chain on the scene bound to t0 of the current draw and binds the result to RESULT_SLOT. Returns false (with a
// one-shot log naming the step) when the game's bloom should draw instead. On success `buffer_rect` holds the scene
// rectangle in the working buffer (x, y, width, height texels).
inline bool OnDraw(reshade::api::command_list* cmd_list, float radius, std::array<float, 4>* buffer_rect) {
  auto* device = cmd_list->get_device();
  if (device->get_api() != reshade::api::device_api::d3d11) {
    LogOnce(LogId::UNSUPPORTED_API, reshade::log::level::warning, "only D3D11 is supported, drawing the game's bloom");
    return false;
  }

  const auto scene_srv = renodx::utils::state::GetBoundResourceView(
      cmd_list, reshade::api::shader_stage::pixel, reshade::api::descriptor_type::shader_resource_view, 0u);
  const auto scene_desc = (scene_srv.handle != 0u ? device->get_resource_desc(device->get_resource_from_view(scene_srv)) : reshade::api::resource_desc{});
  if (scene_srv.handle == 0u || scene_desc.type != reshade::api::resource_type::texture_2d || scene_desc.texture.samples != 1u) {
    LogOnce(LogId::SCENE_INVALID, reshade::log::level::warning,
            std::format("t0 is not a single-sample 2D texture (view {:#x}, type {}, samples {}), drawing the game's bloom",
                        scene_srv.handle, static_cast<uint32_t>(scene_desc.type), scene_desc.texture.samples));
    return false;
  }
  LogOnce(LogId::SCENE_INPUT, reshade::log::level::info,
          std::format("scene t0: format {:#x}, {}x{}", static_cast<uint32_t>(scene_desc.texture.format), scene_desc.texture.width,
                      scene_desc.texture.height));

  std::unique_lock lock(fft.mutex);

  if (fft.device != device) {
    if (fft.device != nullptr) {
      DestroyChain(fft.device);
    }

    const bool created = CreateTexture(device, COMPLEX_FORMAT, true, &fft.buffer_a)
                         && CreateTexture(device, COMPLEX_FORMAT, false, &fft.buffer_b)
                         && CreateTexture(device, SPECTRUM_FORMAT, false, &fft.kernel_spectrum);
    if (!created) {
      DestroyChain(device);
      LogOnce(LogId::CHAIN_FAILED, reshade::log::level::warning, "creating the FFT textures failed, drawing the game's bloom");
      return false;
    }

    SetUpComputePass(&fft.rows_pass, __fft_scene_rows, {fft.buffer_a.srv}, fft.buffer_b.uav, fft.buffer_rect, 0u);
    SetUpComputePass(&fft.columns_pass, __fft_columns, {fft.buffer_b.srv, fft.kernel_spectrum.srv}, fft.buffer_a.uav, fft.buffer_rect, FFT_SIZE);
    SetUpComputePass(&fft.inverse_rows_pass, __fft_inverse_rows, {fft.buffer_a.srv}, fft.buffer_b.uav, fft.buffer_rect, 0u);
    SetUpComputePass(&fft.kernel_rows_pass, __fft_kernel_rows, {}, fft.buffer_b.uav, fft.kernel_params, FFT_SIZE);
    SetUpComputePass(&fft.kernel_columns_pass, __fft_kernel_columns, {fft.buffer_b.srv}, fft.kernel_spectrum.uav, {}, FFT_SIZE);
    fft.device = device;

    LogOnce(LogId::CHAIN_CREATED, reshade::log::level::info,
            std::format("FFT chain created: 2 x {0}x{0} RGBA32F buffers + {0}x{0} R32F kernel spectrum, {1} threads per line",
                        FFT_SIZE, FFT_THREADS));
  }

  if (fft.built_scene_srv.handle != scene_srv.handle || fft.scene_width != scene_desc.texture.width
      || fft.scene_height != scene_desc.texture.height) {
    fft.prefilter_pass.DestroyAll(device);
    fft.prefilter_pass = {};

    // The scene fits IMAGE_FIT_FRACTION of the buffer, centred, with zero padding around it.
    const float scale = static_cast<float>(FFT_SIZE) * IMAGE_FIT_FRACTION
                        / static_cast<float>(std::max(scene_desc.texture.width, scene_desc.texture.height));
    const float rect_width = std::max(std::round(static_cast<float>(scene_desc.texture.width) * scale), 1.f);
    const float rect_height = std::max(std::round(static_cast<float>(scene_desc.texture.height) * scale), 1.f);
    const float rect_x = std::floor((static_cast<float>(FFT_SIZE) - rect_width) * 0.5f);
    const float rect_y = std::floor((static_cast<float>(FFT_SIZE) - rect_height) * 0.5f);
    fft.buffer_rect = {rect_x, rect_y, rect_width, rect_height};
    fft.prefilter_constants = {rect_x,
                               rect_y,
                               rect_width,
                               rect_height,
                               static_cast<float>(scene_desc.texture.width),
                               static_cast<float>(scene_desc.texture.height),
                               0.f,
                               0.f};
    fft.rows_pass.dispatch_group_counts = std::make_tuple(static_cast<uint32_t>(rect_height), 1u, 1u);
    fft.inverse_rows_pass.dispatch_group_counts = fft.rows_pass.dispatch_group_counts;

    auto& prefilter = fft.prefilter_pass;
    prefilter.shader_resource_slots.views = {scene_srv};
    prefilter.render_target_slots.views = {fft.buffer_a.rtv};
    prefilter.pipeline_subobjects.vertex_shader = __swap_chain_proxy_vertex_shader_dx11;
    prefilter.pipeline_subobjects.pixel_shader = __bloom_fft_prefilter;
    prefilter.pipeline_subobjects.render_target_formats = {COMPLEX_FORMAT};
    prefilter.auto_generate_render_target_formats = false;
    prefilter.auto_generate_viewport = false;
    prefilter.viewports = {{
        .x = rect_x,
        .y = rect_y,
        .width = rect_width,
        .height = rect_height,
        .min_depth = 0.f,
        .max_depth = 1.f,
    }};
    prefilter.auto_generate_scissors = false;
    prefilter.scissors = {{
        .left = static_cast<int32_t>(rect_x),
        .top = static_cast<int32_t>(rect_y),
        .right = static_cast<int32_t>(rect_x + rect_width),
        .bottom = static_cast<int32_t>(rect_y + rect_height),
    }};
    prefilter.push_constants[{.slot = 0u, .space = 0u}] = std::span<const float>(fft.prefilter_constants);

    fft.built_scene_srv = scene_srv;
    fft.scene_width = scene_desc.texture.width;
    fft.scene_height = scene_desc.texture.height;
  }

  if (fft.kernel_radius != radius) {
    const float t = std::clamp((radius - RADIUS_MIN) / (RADIUS_MAX - RADIUS_MIN), 0.f, 1.f);
    const float tail_scale = radius * TAIL_SCALE_TEXELS;
    const float tail_exponent = std::lerp(TAIL_EXPONENT_NARROW, TAIL_EXPONENT_WIDE, t);
    fft.kernel_params = {tail_scale, tail_exponent, tail_scale * CORE_SIGMA_RATIO, GLARE_FRACTION};

    const char* failed_step = nullptr;
    if (!fft.kernel_rows_pass.Render(cmd_list)) {
      failed_step = "kernel rows FFT";
    } else if (!fft.kernel_columns_pass.Render(cmd_list)) {
      failed_step = "kernel columns FFT";
    }
    if (failed_step != nullptr) {
      LogOnce(LogId::PASS_FAILED, reshade::log::level::warning, std::format("{} failed, drawing the game's bloom", failed_step));
      return false;
    }
    fft.kernel_radius = radius;
    LogOnce(LogId::KERNEL_BUILT, reshade::log::level::info,
            std::format("kernel spectrum built (radius {:.2f}: tail r0 {:.2f} texels, exponent {:.2f}, core sigma {:.2f})", radius,
                        fft.kernel_params[0], fft.kernel_params[1], fft.kernel_params[2]));
  }

  const char* failed_step = nullptr;
  if (!fft.prefilter_pass.Render(cmd_list)) {
    failed_step = "prefilter";
  } else if (!fft.rows_pass.Render(cmd_list)) {
    failed_step = "forward rows FFT";
  } else if (!fft.columns_pass.Render(cmd_list)) {
    failed_step = "columns FFT, multiply and inverse";
  } else if (!fft.inverse_rows_pass.Render(cmd_list)) {
    failed_step = "inverse rows FFT";
  }
  if (failed_step != nullptr) {
    LogOnce(LogId::PASS_FAILED, reshade::log::level::warning, std::format("{} pass failed, drawing the game's bloom", failed_step));
    return false;
  }

  const reshade::api::resource_view result = fft.buffer_b.srv;
  cmd_list->push_descriptors(
      reshade::api::shader_stage::pixel,
      reshade::api::pipeline_layout{0u},
      0u,
      reshade::api::descriptor_table_update{
          .binding = RESULT_SLOT,
          .count = 1u,
          .type = reshade::api::descriptor_type::shader_resource_view,
          .descriptors = &result,
      });
  fft.result_bound = true;
  *buffer_rect = fft.buffer_rect;

  LogOnce(LogId::FIRST_DISPATCH, reshade::log::level::info,
          std::format("first dispatch: {}x{} scene in a {}x{} rectangle at ({}, {}), radius {:.2f}, result bound to t{}",
                      scene_desc.texture.width, scene_desc.texture.height, static_cast<uint32_t>(fft.buffer_rect[2]),
                      static_cast<uint32_t>(fft.buffer_rect[3]), static_cast<uint32_t>(fft.buffer_rect[0]),
                      static_cast<uint32_t>(fft.buffer_rect[1]), radius, RESULT_SLOT));
  return true;
}

// After the composite draw: unbinds the result so the next frame's passes can write it.
inline void OnDrawn(reshade::api::command_list* cmd_list) {
  {
    std::unique_lock lock(fft.mutex);
    if (!std::exchange(fft.result_bound, false)) return;
  }
  const reshade::api::resource_view none = {0u};
  cmd_list->push_descriptors(
      reshade::api::shader_stage::pixel,
      reshade::api::pipeline_layout{0u},
      0u,
      reshade::api::descriptor_table_update{
          .binding = RESULT_SLOT,
          .count = 1u,
          .type = reshade::api::descriptor_type::shader_resource_view,
          .descriptors = &none,
      });
}

inline void OnDestroyDevice(reshade::api::device* device) {
  std::unique_lock lock(fft.mutex);
  if (fft.device != device) return;
  DestroyChain(device);
}

}  // namespace deadrising_bloom_fft
