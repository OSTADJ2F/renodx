/*
 * Copyright (C) 2026 Carlos Lopez
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include <embed/shaders.h>
#include <include/reshade.hpp>

#include <d3d11.h>

#include <array>
#include <cstdint>
#include <format>
#include <span>

#include "../../utils/render.hpp"
#include "./mv_targets.hpp"
#include "./upscale_dlss.hpp"
#include "./upscale_fsr2.hpp"
#include "./upscale_patch.hpp"

// Placeholder upscale at the depth resolve draw (PS 0x074A7CBC), right after the MV fill. With viewport-only scaling the 3D scene sits in
// the top-left R rectangle of screen-size targets; post and the HUD read full-size frames, so this stretches the rectangle back out:
// the scene color (RTV0 of the last scene-phase main-pass draw) bilinearly, and the r32_float device depth (RTV0 of the resolve draw
// itself) with nearest sampling. Each target is first copied to a screen-size temp, then drawn back into itself from that copy.
// The MV textures are not touched; the fill already ran on the un-upscaled depth.
namespace deadrising_upscale {

namespace internal {

enum class SkipReason : uint8_t { kNone, kInactive, kNotD3d11, kUnscaled, kNoColor, kNoDepthTarget, kBadColor, kBadDepth, kFailed };

struct UpscaleTarget {
  reshade::api::device* device;
  reshade::api::resource temp;
  reshade::api::resource_view temp_srv;
  reshade::api::resource_desc desc;  // of the target the temp was created for
  renodx::utils::render::RenderPass pass;
  uint64_t pass_rtv;
  uint64_t pass_srv;
  std::array<float, 4> constants;  // screen size, render size
  bool logged;
};

inline UpscaleTarget color_target;
inline UpscaleTarget depth_target;
inline SkipReason last_skip = SkipReason::kNone;
inline bool first_run_logged = false;

inline reshade::api::format ViewFormat(reshade::api::format format) {
  switch (format) {
    case reshade::api::format::r16g16b16a16_typeless:
      return reshade::api::format::r16g16b16a16_float;
    case reshade::api::format::r32_typeless:
      return reshade::api::format::r32_float;
    case reshade::api::format::r8g8b8a8_typeless:
      return reshade::api::format::r8g8b8a8_unorm;
    default:
      return format;
  }
}

inline void DestroyUpscaleTarget(UpscaleTarget* target) {
  if (target->device != nullptr) {
    target->pass.DestroyAll(target->device);
    if (target->temp_srv.handle != 0) target->device->destroy_resource_view(target->temp_srv);
    if (target->temp.handle != 0) target->device->destroy_resource(target->temp);
  }
  *target = {};
}

inline void LogSkip(SkipReason reason) {
  if (reason == last_skip) return;
  last_skip = reason;
  constexpr std::array<const char*, 9> TEXT = {"running", "scaling inactive", "not D3D11", "R equals the screen size", "no scene-phase main-pass draw this frame",
                                               "no RTV0 bound at the depth resolve", "scene color target is not a screen-size 2D texture",
                                               "depth target is not a screen-size 2D texture", "pass failed"};
  Log(reshade::log::level::info, std::format("post pass skipped: {}", TEXT[static_cast<size_t>(reason)]));
}

// Copies `rtv`'s resource into the target's screen-size temp (recreated on device, size or format change) and draws it back into the
// resource through `pixel_shader`, stretching the top-left render-size rectangle. Returns false when the pass could not run.
inline bool UpscaleResource(reshade::api::command_list* cmd_list, UpscaleTarget* target, reshade::api::resource_view rtv, std::span<const uint8_t> pixel_shader, const char* name) {
  reshade::api::device* device = cmd_list->get_device();
  const reshade::api::resource resource = device->get_resource_from_view(rtv);
  const reshade::api::resource_desc desc = device->get_resource_desc(resource);
  const reshade::api::format view_format = ViewFormat(desc.texture.format);

  if (target->device != device || target->desc.texture.width != desc.texture.width || target->desc.texture.height != desc.texture.height
      || target->desc.texture.format != desc.texture.format) {
    DestroyUpscaleTarget(target);
    reshade::api::resource_desc temp_desc = desc;
    temp_desc.heap = reshade::api::memory_heap::gpu_only;
    temp_desc.usage = reshade::api::resource_usage::shader_resource | reshade::api::resource_usage::copy_dest;
    temp_desc.flags = reshade::api::resource_flags::none;
    target->device = device;
    target->desc = desc;
    if (!device->create_resource(temp_desc, nullptr, reshade::api::resource_usage::shader_resource, &target->temp)
        || !device->create_resource_view(target->temp, reshade::api::resource_usage::shader_resource, reshade::api::resource_view_desc(view_format), &target->temp_srv)) {
      Log(reshade::log::level::warning, std::format("{} temp creation failed ({}x{} format {})", name, desc.texture.width, desc.texture.height, static_cast<uint32_t>(desc.texture.format)));
      DestroyUpscaleTarget(target);
      return false;
    }
    Log(reshade::log::level::info, std::format("{} temp created: {}x{} format {}", name, desc.texture.width, desc.texture.height, static_cast<uint32_t>(desc.texture.format)));
  }

  if (target->pass_rtv != rtv.handle || target->pass_srv != target->temp_srv.handle) {
    target->pass.DestroyAll(device);
    target->pass = {};
    target->pass.shader_resource_slots.views = {target->temp_srv};
    target->pass.render_target_slots.views = {rtv};
    target->pass.pipeline_subobjects.vertex_shader = __swap_chain_proxy_vertex_shader_dx11;
    target->pass.pipeline_subobjects.pixel_shader = pixel_shader;
    target->pass.pipeline_subobjects.render_target_formats = {view_format};
    target->pass.auto_generate_render_target_formats = false;
    target->pass.push_constants[{.slot = 0u, .space = 0u}] = std::span<const float>(target->constants);
    target->pass_rtv = rtv.handle;
    target->pass_srv = target->temp_srv.handle;
  }

  const RenderSize screen = CurrentScreenSize();
  const RenderSize render = CurrentRenderSize();
  target->constants = {static_cast<float>(screen.width), static_cast<float>(screen.height), static_cast<float>(render.width), static_cast<float>(render.height)};
  cmd_list->copy_resource(resource, target->temp);
  return target->pass.Render(cmd_list);
}

}  // namespace internal

// Runs the placeholder upscale (call from the depth resolve draw, after RunFill; once per frame since the resolve draws once).
inline void RunUpscale(reshade::api::command_list* cmd_list) {
  using namespace internal;
  using deadrising_mv::internal::render;
  if (!scaling_active.load(std::memory_order_relaxed) || !deadrising_mv::internal::capture_active.load(std::memory_order_relaxed)
      || !deadrising_mv::internal::OnRenderThread()) {
    LogSkip(SkipReason::kInactive);
    return;
  }
  reshade::api::device* device = cmd_list->get_device();
  if (device->get_api() != reshade::api::device_api::d3d11) {
    LogSkip(SkipReason::kNotD3d11);
    return;
  }
  const RenderSize screen = CurrentScreenSize();
  const uint32_t mode = upscaler_mode.load(std::memory_order_relaxed);
  const bool dlss_wanted = mode == UPSCALER_DLSS && DlssAvailable(nullptr);
  const bool fsr2_wanted = mode == UPSCALER_FSR2 && Fsr2Available(nullptr);
  const bool stretch = CurrentRenderSize() != screen;
  if (!stretch && !dlss_wanted && !fsr2_wanted) {
    LogSkip(SkipReason::kUnscaled);
    return;
  }
  if (render.main_rtv0_frame != render.frame || render.main_rtv0 == 0) {
    LogSkip(SkipReason::kNoColor);
    return;
  }
  const reshade::api::resource_view color_rtv = {render.main_rtv0};
  const reshade::api::resource_view depth_rtv = renodx::utils::state::GetRenderTarget(cmd_list, 0);
  if (depth_rtv.handle == 0) {
    LogSkip(SkipReason::kNoDepthTarget);
    return;
  }
  const reshade::api::resource_desc color_desc = device->get_resource_desc(device->get_resource_from_view(color_rtv));
  const reshade::api::resource_desc depth_desc = device->get_resource_desc(device->get_resource_from_view(depth_rtv));
  const auto is_screen_2d = [&screen](const reshade::api::resource_desc& desc) {
    return desc.type == reshade::api::resource_type::texture_2d && desc.texture.samples == 1 && desc.texture.width == screen.width && desc.texture.height == screen.height;
  };
  if (!is_screen_2d(color_desc)) {
    LogSkip(SkipReason::kBadColor);
    return;
  }
  if (!is_screen_2d(depth_desc)) {
    LogSkip(SkipReason::kBadDepth);
    return;
  }
  if (!color_target.logged) {
    color_target.logged = true;
    Log(reshade::log::level::info, std::format("scene color resource: view {:#x} format {} {}x{}", color_rtv.handle, static_cast<uint32_t>(color_desc.texture.format), color_desc.texture.width,
                                              color_desc.texture.height));
  }
  if (!depth_target.logged) {
    depth_target.logged = true;
    Log(reshade::log::level::info, std::format("depth resource: view {:#x} format {} {}x{}", depth_rtv.handle, static_cast<uint32_t>(depth_desc.texture.format), depth_desc.texture.width,
                                              depth_desc.texture.height));
  }

  // The passes restore the snapshot-tracked state themselves; blending is forced off for them and the fixed-function states are put back natively.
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

  // DLSS and FSR 2.2.1 read the unstretched color and depth and replace the color stretch; the depth keeps the nearest stretch (Native AA stretches nothing).
  const reshade::api::resource color_resource = device->get_resource_from_view(color_rtv);
  const reshade::api::resource depth_resource = device->get_resource_from_view(depth_rtv);
  bool color_done = (dlss_wanted && RunDlss(cmd_list, color_resource, depth_resource)) || (fsr2_wanted && RunFsr2(cmd_list, color_resource, depth_resource));
  if (!color_done && stretch) color_done = UpscaleResource(cmd_list, &color_target, color_rtv, __upscale_blit, "scene color");
  const bool depth_done = !stretch || UpscaleResource(cmd_list, &depth_target, depth_rtv, __upscale_depth, "depth");

  context->OMSetBlendState(blend_state, blend_factor.data(), sample_mask);
  context->OMSetDepthStencilState(depth_stencil_state, stencil_ref);
  context->RSSetState(rasterizer_state);
  if (blend_state != nullptr) blend_state->Release();
  if (depth_stencil_state != nullptr) depth_stencil_state->Release();
  if (rasterizer_state != nullptr) rasterizer_state->Release();

  if ((!color_done && stretch) || !depth_done) {
    LogSkip(SkipReason::kFailed);
    return;
  }
  LogSkip(SkipReason::kNone);
  if (!first_run_logged) {
    first_run_logged = true;
    Log(reshade::log::level::info, std::format("first post upscale done (frame {}, R {}x{} -> {}x{})", render.frame, CurrentRenderSize().width, CurrentRenderSize().height, screen.width,
                                              screen.height));
  }
}

// Releases the backends that are not the active one (live switching DLSS <-> FSR 2.2.1 <-> Off): the DLSS feature and the FSR context with their output
// textures are destroyed the first present after the switch. `mode` is the effective upscaler mode (0, UPSCALER_DLSS, UPSCALER_FSR2).
inline void ReleaseInactiveUpscalers(uint32_t mode) {
  if (mode != internal::UPSCALER_DLSS && internal::dlss.feature != nullptr) {
    internal::ReleaseDlssFeature();
    internal::Log(reshade::log::level::info, "DLSS feature released (upscaler switched away)");
  }
  if (mode != internal::UPSCALER_FSR2) internal::DestroyFsr2Context("upscaler switched away");
}

inline void OnUpscaleDestroyDevice(reshade::api::device* device) {
  for (internal::UpscaleTarget* target : {&internal::color_target, &internal::depth_target}) {
    if (target->device == device) internal::DestroyUpscaleTarget(target);
  }
  OnDlssDestroyDevice(device);
  OnFsr2DestroyDevice(device);
}

}  // namespace deadrising_upscale
