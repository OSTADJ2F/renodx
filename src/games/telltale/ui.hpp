/*
 * Copyright (C) 2024 Carlos Lopez
 * SPDX-License-Identifier: MIT
 */

// UI separation (port of Luma 1's UI texture, TWD main.cpp TryDrawUIOnUITexture): from the start of the UI phase every draw into the
// scene (or the swapchain) is redrawn into a mod-owned R16G16B16A16_FLOAT texture and skipped on screen. The final pass composites that
// texture over the scene in linear with its own UI Brightness (final.hlsli).
//
// UI phase: starts at the first draw of a phase start pixel shader (the game's grade; Batman also the SMAA blend) or of a pipeline the
// tonemap recipe patched (once the mask composite 0xD502A098 has drawn, as in Luma), and ends at the final pass draw. It is reset at present.
// In the phase, RT0 of every draw except the final pass becomes the UI texture (cleared to 0 once per frame). The depth buffer and the other
// targets are kept, and the RT0 blend is patched so the alpha channel accumulates coverage (colour blend as the game set it, so the texture
// is premultiplied). The game's targets and blend state are restored right after the draw.
//
// Final pass: for a frame with a UI phase, this file binds the texture's shader resource view at t1 for the final draw (the previous t1
// binding is restored afterwards) and the shader reads it when shader_injection.ui_composite is set (set at phase start, cleared at
// present). The final pass's t0 is then the scene without the UI: GetFrameUiView returns the UI half of that split for the frame
// generation HUD-less input.
//
// UI-only screens (title, splash, menus without a 3D scene) draw no phase start shader, so no phase would start. Title-agnostic rule: when
// a frame reaches the final pass without a UI phase, the mode is armed and the next frame starts the UI phase at its first draw into the
// scene target (the previous final pass's t0) or the swapchain. A frame that then draws a phase start shader (or the recipe patched
// tonemap) was a scene frame after all: the phase restarts as normal, the UI texture is cleared, and the mode disarms at present. Draws
// before that start in such a transition frame were already redirected, so that frame can lose them (one frame lag at a screen change).
// Draws into the swapchain after the final pass are only counted and logged (they are not redirected).
//
// Dev switch (ReShade.ini): [renodx-telltale-dev] UiRedirect=0 turns the separation off (default 1). Read once at attach.
//
// Wiring: call telltale::ui::Use(fdw_reason) right before renodx::mods::shader::Use(fdw_reason, ...) in DllMain, for both
// DLL_PROCESS_ATTACH and DLL_PROCESS_DETACH. The mods::shader call attaches utils::command_action, whose draw events this header's
// callbacks depend on.

#pragma once

#include <d3d11.h>
#include <dxgi.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <format>
#include <include/reshade.hpp>
#include <mutex>
#include <shared_mutex>
#include <span>
#include <string>
#include <type_traits>
#include <utility>

#include "../../utils/command_action.hpp"
#include "../../utils/resource.hpp"
#include "../../utils/state.hpp"
#include "../../utils/swapchain.hpp"
#include "./patch_constants.hpp"
#include "./settings.hpp"
#include "./title.hpp"
#include "./tonemap_patch.hpp"

namespace telltale::ui {

namespace internal {

namespace command_action = renodx::utils::command_action;

static constexpr const char* CONFIG_SECTION = "renodx-telltale-dev";
static constexpr const char* CONFIG_KEY = "UiRedirect";

// The final shaders read the UI texture at t1 (t0 is the scene).
static constexpr UINT FINAL_UI_SLOT = 1u;

// Both titles: the mask composite precedes the tonemap slot, which is how a recipe patched tonemap is told from other patched shaders.
static constexpr uint32_t MASK_COMPOSITE_HASH = 0xD502A098u;

// Luma-Batman main.cpp ui_phase_start_pixel_shader_hashes: the grade passes plus the SMAA neighborhood blend (0xA2F34C2E). A 3D backdrop
// can still draw after the tonemap, so on Batman the blend is the dependable start.
static constexpr std::array<uint32_t, 13> BATMAN_PHASE_START_HASHES = {
    0x70F2E90Eu, 0xF0D113B3u, 0xB4511668u, 0x0855D3C9u, 0xF3B2850Eu, 0x588F0A7Du, 0x71E80209u,
    0x1AF00D20u, 0x2A9397C5u, 0xF51A688Du, 0x0A252228u, 0x50D40DD5u, 0xA2F34C2Eu};
static constexpr uint32_t BATMAN_PHASE_END_HASH = 0xB63CFF4Eu;

// Luma-TWD main.cpp ui_phase_start_pixel_shader_hashes: the scene grade's pixel shaders.
static constexpr std::array<uint32_t, 15> TWD_PHASE_START_HASHES = {
    0x70F2E90Eu, 0xF0D113B3u, 0xB4511668u, 0x0855D3C9u, 0xF3B2850Eu, 0x588F0A7Du, 0x71E80209u, 0x1AF00D20u,
    0x2A9397C5u, 0xF51A688Du, 0x0A252228u, 0x50D40DD5u, 0x70170639u, 0xE5BFCF53u, 0xF29AB300u};
static constexpr uint32_t TWD_PHASE_END_HASH = 0x60C4D3EEu;

static constexpr float CLEAR_COLOR[4] = {0.f, 0.f, 0.f, 0.f};
static constexpr float OPAQUE_BLEND_FACTOR[4] = {1.f, 1.f, 1.f, 1.f};

// Written once at attach, before any event is registered; read without a lock afterwards.
struct Config {
  std::span<const uint32_t> phase_start_hashes;
  uint32_t phase_end_hash = 0u;
};
static Config config;

struct Phase {
  bool active = false;
  bool mask_composite_drawn = false;
  // The UI texture was cleared this frame and the final pass composites it.
  bool frame_has_ui = false;
  // Resource identity (pointer value, never dereferenced) of RT0 at the phase start draw.
  uintptr_t target = 0u;
  // The phase was started by the UI-only rule (not by a phase start shader).
  bool ui_only = false;
  // The final pass drew this frame; draws into the swapchain after it are counted.
  bool final_drawn = false;
  uint32_t post_final_draws = 0u;
};

struct State {
  std::shared_mutex mutex;
  Phase phase;
  // Persist across frames: the last frame reached the final pass without a UI phase, and that pass's t0 (the scene target).
  bool ui_only_armed = false;
  uintptr_t scene_target = 0u;
  uint32_t width = 0u;
  uint32_t height = 0u;
  Microsoft::WRL::ComPtr<ID3D11Texture2D> texture;
  Microsoft::WRL::ComPtr<ID3D11RenderTargetView> rtv;
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> srv;
};
static State ui_state;

// Draws seen this frame (every draw, reset at present): the index logged with the phase start.
static std::atomic_uint32_t frame_draw_index = 0u;

struct LoggedFlags {
  std::atomic<bool> phase_start;
  std::atomic<bool> first_draw;
  std::atomic<bool> texture_created;
  std::atomic<bool> first_redirect;
  std::atomic<bool> phase_end;
  std::atomic<bool> non_ui_target;
  std::atomic<bool> final_composite;
  std::atomic<bool> ui_only_engaged;
  std::atomic<bool> ui_only_disengaged;
  std::atomic<bool> ui_only_start;
  std::atomic<bool> ui_only_restart;
  std::atomic<bool> post_final_draw;
  std::atomic<bool> post_final_count;
};
static LoggedFlags logged;

enum class Failure : uint8_t {
  WRONG_API,
  DEFERRED_CONTEXT,
  NO_RENDER_TARGET,
  UNSUPPORTED_TARGET,
  TEXTURE_CREATE,
  BLEND_CREATE,
  COUNT,
};
static std::array<std::atomic<bool>, static_cast<size_t>(Failure::COUNT)> failure_logged = {};

inline void LogOnce(std::atomic<bool>* flag, reshade::log::level level, const std::string& message) {
  if (flag->exchange(true)) return;
  reshade::log::message(level, ("telltale: ui: " + message).c_str());
}

inline void LogFailure(Failure failure, const std::string& reason) {
  LogOnce(&failure_logged[static_cast<size_t>(failure)], reshade::log::level::warning, "FAILED: " + reason);
}

// Owns the references OMGetRenderTargets adds.
struct BoundTargets {
  std::array<ID3D11RenderTargetView*, D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT> rtvs = {};
  ID3D11DepthStencilView* dsv = nullptr;

  explicit BoundTargets(ID3D11DeviceContext* native_context) {
    native_context->OMGetRenderTargets(static_cast<UINT>(rtvs.size()), rtvs.data(), &dsv);
  }
  BoundTargets(const BoundTargets&) = delete;
  BoundTargets& operator=(const BoundTargets&) = delete;
  ~BoundTargets() {
    for (auto* rtv : rtvs) {
      if (rtv != nullptr) {
        rtv->Release();
      }
    }
    if (dsv != nullptr) {
      dsv->Release();
    }
  }
};

// The immediate D3D11 context of the command list, or nullptr (logged) for any other API or a deferred context.
inline ID3D11DeviceContext* GetImmediateContext(reshade::api::command_list* cmd_list) {
  if (cmd_list->get_device()->get_api() != reshade::api::device_api::d3d11) {
    LogFailure(Failure::WRONG_API, "device is not D3D11");
    return nullptr;
  }
  auto* native_context = reinterpret_cast<ID3D11DeviceContext*>(static_cast<uintptr_t>(cmd_list->get_native()));
  if (native_context->GetType() != D3D11_DEVICE_CONTEXT_IMMEDIATE) {
    LogFailure(Failure::DEFERRED_CONTEXT, "UI phase draw seen on a deferred context");
    return nullptr;
  }
  return native_context;
}

// False when the view does not target a 2D texture.
inline bool GetTargetTexture(
    ID3D11RenderTargetView* view,
    Microsoft::WRL::ComPtr<ID3D11Texture2D>* texture,
    D3D11_TEXTURE2D_DESC* desc) {
  Microsoft::WRL::ComPtr<ID3D11Resource> resource;
  view->GetResource(resource.GetAddressOf());
  if (resource == nullptr || FAILED(resource.As(texture))) return false;
  (*texture)->GetDesc(desc);
  return true;
}

inline uintptr_t GetResourceIdentity(ID3D11Texture2D* texture) {
  return reinterpret_cast<uintptr_t>(static_cast<ID3D11Resource*>(texture));
}

// Creates the UI texture on demand and recreates it on a size change. No lock is held across D3D calls.
inline bool EnsureTexture(
    ID3D11DeviceContext* native_context,
    uint32_t width,
    uint32_t height,
    Microsoft::WRL::ComPtr<ID3D11RenderTargetView>* rtv) {
  {
    const std::shared_lock lock(ui_state.mutex);
    if (ui_state.rtv != nullptr && ui_state.width == width && ui_state.height == height) {
      *rtv = ui_state.rtv;
      return true;
    }
  }

  Microsoft::WRL::ComPtr<ID3D11Device> device;
  native_context->GetDevice(device.GetAddressOf());
  const D3D11_TEXTURE2D_DESC texture_desc = {
      .Width = width,
      .Height = height,
      .MipLevels = 1u,
      .ArraySize = 1u,
      .Format = DXGI_FORMAT_R16G16B16A16_FLOAT,
      .SampleDesc = {.Count = 1u, .Quality = 0u},
      .Usage = D3D11_USAGE_DEFAULT,
      .BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE,
  };
  Microsoft::WRL::ComPtr<ID3D11Texture2D> texture;
  Microsoft::WRL::ComPtr<ID3D11RenderTargetView> new_rtv;
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> new_srv;
  HRESULT result = device->CreateTexture2D(&texture_desc, nullptr, texture.GetAddressOf());
  if (SUCCEEDED(result)) {
    result = device->CreateRenderTargetView(texture.Get(), nullptr, new_rtv.GetAddressOf());
  }
  if (SUCCEEDED(result)) {
    result = device->CreateShaderResourceView(texture.Get(), nullptr, new_srv.GetAddressOf());
  }
  if (FAILED(result)) {
    LogFailure(Failure::TEXTURE_CREATE,
               std::format("UI texture {}x{} creation failed, hr=0x{:08X}", width, height, static_cast<uint32_t>(result)));
    return false;
  }

  {
    // Swap so the previous texture is released after the lock is dropped.
    const std::unique_lock lock(ui_state.mutex);
    ui_state.texture.Swap(texture);
    ui_state.rtv.Swap(new_rtv);
    ui_state.srv.Swap(new_srv);
    ui_state.width = width;
    ui_state.height = height;
    *rtv = ui_state.rtv;
  }
  LogOnce(&logged.texture_created, reshade::log::level::info,
          std::format("UI texture created: format=R16G16B16A16_FLOAT size={}x{}", width, height));
  return true;
}

inline void ResetState() {
  Microsoft::WRL::ComPtr<ID3D11Texture2D> texture;
  Microsoft::WRL::ComPtr<ID3D11RenderTargetView> rtv;
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> srv;
  {
    const std::unique_lock lock(ui_state.mutex);
    ui_state.texture.Swap(texture);
    ui_state.rtv.Swap(rtv);
    ui_state.srv.Swap(srv);
    ui_state.width = 0u;
    ui_state.height = 0u;
    ui_state.phase = {};
    ui_state.ui_only_armed = false;
    ui_state.scene_target = 0u;
  }
  shader_injection.ui_composite = 0.f;
}

}  // namespace internal

// The UI half of the frame's scene/UI split: the premultiplied UI texture view the final pass composites over its t0. False when no UI
// phase ran this frame (then the final pass's t0 is already the whole image).
inline bool GetFrameUiView(Microsoft::WRL::ComPtr<ID3D11ShaderResourceView>* view) {
  const std::shared_lock lock(internal::ui_state.mutex);
  if (!internal::ui_state.phase.frame_has_ui || internal::ui_state.srv == nullptr) return false;
  *view = internal::ui_state.srv;
  return true;
}

namespace internal {

// Starts the UI phase: sizes the UI texture, clears it once per frame, and remembers the scene target the UI draws into. A phase start
// shader that arrives in a UI-only phase restarts it: the texture is cleared again and the phase is a normal one. False if it did not start.
inline bool StartPhase(reshade::api::command_list* cmd_list, uint32_t pixel_hash, bool ui_only) {
  auto* native_context = GetImmediateContext(cmd_list);
  if (native_context == nullptr) return false;

  const BoundTargets targets(native_context);
  Microsoft::WRL::ComPtr<ID3D11Texture2D> target_texture;
  D3D11_TEXTURE2D_DESC target_desc = {};
  if (targets.rtvs[0] == nullptr || !GetTargetTexture(targets.rtvs[0], &target_texture, &target_desc)) {
    LogFailure(Failure::NO_RENDER_TARGET, "no 2D RT0 bound at phase start");
    return false;
  }

  Microsoft::WRL::ComPtr<ID3D11RenderTargetView> ui_rtv;
  if (!EnsureTexture(native_context, target_desc.Width, target_desc.Height, &ui_rtv)) return false;

  // A grade pass can repeat inside the phase: only the first one of the frame clears the texture.
  bool already_cleared = false;
  bool restarted_ui_only = false;
  {
    const std::shared_lock lock(ui_state.mutex);
    restarted_ui_only = ui_state.phase.ui_only && !ui_only;
    already_cleared = ui_state.phase.frame_has_ui && !restarted_ui_only;
  }
  if (!already_cleared) {
    native_context->ClearRenderTargetView(ui_rtv.Get(), CLEAR_COLOR);
  }

  {
    const std::unique_lock lock(ui_state.mutex);
    ui_state.phase.active = true;
    ui_state.phase.frame_has_ui = true;
    ui_state.phase.target = GetResourceIdentity(target_texture.Get());
    ui_state.phase.ui_only = ui_only;
  }
  shader_injection.ui_composite = 1.f;
  if (restarted_ui_only) {
    LogOnce(&logged.ui_only_restart, reshade::log::level::info,
            std::format("UI-only phase restarted: pixel shader 0x{:08X} (a scene frame), UI texture cleared, draws before it are lost for that frame", pixel_hash));
  }
  if (ui_only) {
    LogOnce(&logged.ui_only_start, reshade::log::level::info,
            std::format("UI-only phase started at draw {} of the frame (pixel shader 0x{:08X}), RT0 {}x{}",
                        frame_draw_index.load(std::memory_order_relaxed), pixel_hash, target_desc.Width, target_desc.Height));
    return true;
  }
  LogOnce(&logged.phase_start, reshade::log::level::info,
          std::format("UI phase started at draw {} of the frame (pixel shader 0x{:08X}), RT0 {}x{}",
                      frame_draw_index.load(std::memory_order_relaxed), pixel_hash, target_desc.Width, target_desc.Height));
  return true;
}

// Per-hash callback of the phase start shaders (starts the phase) and the mask composite (arms the recipe patched tonemap start).
struct PhaseStartCallback {
  template <typename Context>
  command_action::CallbackResult<Context> operator()(Context& context) const {
    if (context.matched_shader_hash == MASK_COMPOSITE_HASH) {
      const std::unique_lock lock(ui_state.mutex);
      ui_state.phase.mask_composite_drawn = true;
      return {};
    }
    StartPhase(context.cmd_list, context.matched_shader_hash, false);
    return {};
  }
};

// The previous t1 binding of the final draw, restored after it. Commands of one context run on one thread.
static thread_local Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> previous_final_view;

// Per-hash callback of the final shader: binds the UI texture at t1 for the draw.
struct FinalDrawCallback {
  template <typename Context>
  command_action::CallbackResult<Context> operator()(Context& context) const {
    auto* native_context = GetImmediateContext(context.cmd_list);
    if (native_context == nullptr) return {};

    // The final pass's t0 is the scene target: the UI-only rule starts the next frame's phase on draws into it.
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> scene_view;
    native_context->PSGetShaderResources(0u, 1u, scene_view.GetAddressOf());
    Microsoft::WRL::ComPtr<ID3D11Resource> scene_resource;
    if (scene_view != nullptr) {
      scene_view->GetResource(scene_resource.GetAddressOf());
    }
    {
      const std::unique_lock lock(ui_state.mutex);
      ui_state.phase.final_drawn = true;
      ui_state.scene_target = reinterpret_cast<uintptr_t>(scene_resource.Get());
    }

    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> ui_view;
    if (!GetFrameUiView(&ui_view)) return {};

    native_context->PSGetShaderResources(FINAL_UI_SLOT, 1u, previous_final_view.ReleaseAndGetAddressOf());
    ID3D11ShaderResourceView* const ui_views[] = {ui_view.Get()};
    native_context->PSSetShaderResources(FINAL_UI_SLOT, 1u, ui_views);
    LogOnce(&logged.final_composite, reshade::log::level::info,
            std::format("final composite bound: UI texture at t1 for final shader 0x{:08X}", context.matched_shader_hash));

    return {.post_callback = [](Context& post_context, const void* /*data*/) {
      auto* post_native_context = GetImmediateContext(post_context.cmd_list);
      if (post_native_context != nullptr) {
        ID3D11ShaderResourceView* const previous_views[] = {previous_final_view.Get()};
        post_native_context->PSSetShaderResources(FINAL_UI_SLOT, 1u, previous_views);
      }
      previous_final_view.Reset();
    }};
  }
};

// Global per-draw hook: starts the phase at a recipe patched tonemap, and while the phase is active redirects UI draws to the UI texture
// and skips the original draw.
template <typename Arguments>
inline command_action::CallbackResult<command_action::CommandContext<Arguments>> HandleDraw(
    command_action::CommandContext<Arguments>* context) {
  frame_draw_index.fetch_add(1u, std::memory_order_relaxed);

  struct Snapshot {
    Phase phase;
    bool ui_only_armed;
    uintptr_t scene_target;
  };
  auto snapshot = [] {
    const std::shared_lock lock(ui_state.mutex);
    return Snapshot{ui_state.phase, ui_state.ui_only_armed, ui_state.scene_target};
  }();
  auto& phase = snapshot.phase;

  // A tonemap variant the hash list does not know: the recipe patched it, and it draws right after the mask composite. In a UI-only phase
  // it restarts the phase as a normal one.
  if ((!phase.active || phase.ui_only) && phase.mask_composite_drawn && !phase.final_drawn && !(phase.frame_has_ui && !phase.ui_only)
      && patch_constants::GetFlaggedReason(context->cmd_list) == tonemap_patch::RecipeName()) {
    StartPhase(context->cmd_list, renodx::utils::state::GetCurrentShaderHash(
                                      context->cmd_list, reshade::api::pipeline_stage::pixel_shader, &context->bound_state_cache),
               false);
    return {};
  }

  // Draws only matter in the phase, after the final pass (counted), or while looking for the UI-only start.
  const bool looking_for_ui_only_start = snapshot.ui_only_armed && !phase.frame_has_ui;
  if (!phase.active && !phase.final_drawn && !looking_for_ui_only_start) return {};

  const auto pixel_hash = renodx::utils::state::GetCurrentShaderHash(
      context->cmd_list, reshade::api::pipeline_stage::pixel_shader, &context->bound_state_cache);
  const bool is_phase_start_hash = std::ranges::find(config.phase_start_hashes, pixel_hash) != config.phase_start_hashes.end();

  if (!phase.active) {
    if (pixel_hash == config.phase_end_hash || is_phase_start_hash || pixel_hash == MASK_COMPOSITE_HASH) return {};
    auto* idle_context = GetImmediateContext(context->cmd_list);
    if (idle_context == nullptr) return {};
    const BoundTargets idle_targets(idle_context);
    Microsoft::WRL::ComPtr<ID3D11Texture2D> idle_texture;
    D3D11_TEXTURE2D_DESC idle_desc = {};
    if (idle_targets.rtvs[0] == nullptr || !GetTargetTexture(idle_targets.rtvs[0], &idle_texture, &idle_desc)) return {};
    const auto idle_identity = GetResourceIdentity(idle_texture.Get());
    const bool is_back_buffer = renodx::utils::resource::shared.data != nullptr
                                && renodx::utils::swapchain::IsBackBuffer(reshade::api::resource{static_cast<uint64_t>(idle_identity)});

    if (phase.final_drawn) {
      // Any target counts: RenoDX's clone of the swapchain is not itself flagged as the back buffer, so the log says what it is.
      bool is_clone = false;
      bool is_swap_chain = false;
      if (renodx::utils::resource::shared.data != nullptr) {
        renodx::utils::resource::GetResourceInfo(reshade::api::resource{static_cast<uint64_t>(idle_identity)},
                                                 [&](const renodx::utils::resource::ResourceInfo& info) {
                                                   is_clone = info.is_clone;
                                                   is_swap_chain = info.is_swap_chain;
                                                 });
      }
      {
        const std::unique_lock lock(ui_state.mutex);
        ui_state.phase.post_final_draws++;
      }
      LogOnce(&logged.post_final_draw, reshade::log::level::info,
              std::format("draw after the final pass (left unchanged): pixel shader 0x{:08X}, RT0 resource 0x{:X} {}x{} DXGI_FORMAT({}), clone={}, swapchain={}, scene target={}",
                          pixel_hash, idle_identity, idle_desc.Width, idle_desc.Height, static_cast<uint32_t>(idle_desc.Format), is_clone,
                          is_swap_chain, idle_identity == snapshot.scene_target));
      return {};
    }

    // UI-only start: the first draw into the previous final pass's t0 or the swapchain.
    if (!is_back_buffer && idle_identity != snapshot.scene_target) return {};
    if (!StartPhase(context->cmd_list, pixel_hash, true)) return {};
    phase.active = true;
    phase.ui_only = true;
    phase.target = idle_identity;
  }

  if (pixel_hash == config.phase_end_hash) {
    {
      const std::unique_lock lock(ui_state.mutex);
      ui_state.phase.active = false;
      ui_state.phase.final_drawn = true;
    }
    LogOnce(&logged.phase_end, reshade::log::level::info, std::format("phase end seen (pixel shader 0x{:08X})", pixel_hash));
    return {};
  }
  // The grade draws that start the phase are not UI, even if one repeats inside the phase. In a UI-only phase the mask composite marks a
  // scene frame, so it is left alone too.
  if (is_phase_start_hash || (phase.ui_only && pixel_hash == MASK_COMPOSITE_HASH)) return {};

  auto* native_context = GetImmediateContext(context->cmd_list);
  if (native_context == nullptr) return {};

  const BoundTargets targets(native_context);
  if (targets.rtvs[0] == nullptr) return {};
  Microsoft::WRL::ComPtr<ID3D11Texture2D> target_texture;
  D3D11_TEXTURE2D_DESC target_desc = {};
  if (!GetTargetTexture(targets.rtvs[0], &target_texture, &target_desc)) return {};

  // UI draws target the scene (the phase start target) or the swapchain.
  const auto target_identity = GetResourceIdentity(target_texture.Get());
  const bool is_ui_target = target_identity == phase.target || (phase.ui_only && target_identity == snapshot.scene_target)
                            || (renodx::utils::resource::shared.data != nullptr
                                && renodx::utils::swapchain::IsBackBuffer(reshade::api::resource{static_cast<uint64_t>(target_identity)}));
  if (!is_ui_target) {
    LogOnce(&logged.non_ui_target, reshade::log::level::info,
            std::format("first in-phase draw outside the UI target skipped: pixel shader 0x{:08X}, RT0 resource 0x{:X}, phase target 0x{:X}",
                        pixel_hash, target_identity, phase.target));
    return {};
  }
  if (target_desc.SampleDesc.Count != 1u || target_desc.ArraySize != 1u) {
    LogFailure(Failure::UNSUPPORTED_TARGET,
               std::format("UI target is not a single-sample single-slice texture (samples={}, array={})",
                           target_desc.SampleDesc.Count, target_desc.ArraySize));
    return {};
  }

  if (!logged.first_draw.load()) {
    bool is_clone = false;
    bool is_tracked = false;
    if (renodx::utils::resource::shared.data != nullptr) {
      is_tracked = renodx::utils::resource::GetResourceViewInfo(
          reshade::api::resource_view{static_cast<uint64_t>(reinterpret_cast<uintptr_t>(targets.rtvs[0]))},
          [&](const renodx::utils::resource::ResourceViewInfo& info) { is_clone = info.is_clone; });
    }
    const char* clone_text = (is_tracked ? (is_clone ? "yes" : "no") : "untracked");
    LogOnce(&logged.first_draw, reshade::log::level::info,
            std::format("first UI draw: pixel shader 0x{:08X}, RT0 format=DXGI_FORMAT({}) size={}x{}, renodx clone={}, depth stencil={}",
                        pixel_hash, static_cast<uint32_t>(target_desc.Format), target_desc.Width, target_desc.Height, clone_text,
                        (targets.dsv != nullptr ? "bound" : "none")));
  }

  Microsoft::WRL::ComPtr<ID3D11RenderTargetView> ui_rtv;
  if (!EnsureTexture(native_context, target_desc.Width, target_desc.Height, &ui_rtv)) return {};

  // Patch RT0's blend so the UI texture accumulates coverage in alpha; the colour blend stays as the game set it.
  Microsoft::WRL::ComPtr<ID3D11BlendState> game_blend;
  FLOAT game_blend_factor[4] = {};
  UINT game_sample_mask = 0u;
  native_context->OMGetBlendState(game_blend.GetAddressOf(), game_blend_factor, &game_sample_mask);

  D3D11_BLEND_DESC blend_desc = {};
  if (game_blend != nullptr) {
    game_blend->GetDesc(&blend_desc);
  } else {
    // The default blend state: no blending, all channels written.
    for (auto& render_target : blend_desc.RenderTarget) {
      render_target.RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
    }
  }
  auto& render_target_blend = blend_desc.RenderTarget[0];
  bool uses_opaque_blend_factor = false;
  if (render_target_blend.BlendEnable != FALSE) {
    if (render_target_blend.DestBlend == D3D11_BLEND_ONE) {
      // Additive UI keeps the alpha, so it does not leak into the coverage.
      render_target_blend.SrcBlendAlpha = D3D11_BLEND_ZERO;
      render_target_blend.DestBlendAlpha = D3D11_BLEND_ONE;
    } else {
      render_target_blend.SrcBlendAlpha = D3D11_BLEND_ONE;
      render_target_blend.DestBlendAlpha = D3D11_BLEND_INV_SRC_ALPHA;
    }
    render_target_blend.BlendOpAlpha = D3D11_BLEND_OP_ADD;
  } else {
    // Opaque UI: the colour write is unchanged (ONE / ZERO) and the alpha becomes 1 from the blend factor.
    render_target_blend.BlendEnable = TRUE;
    render_target_blend.SrcBlend = D3D11_BLEND_ONE;
    render_target_blend.DestBlend = D3D11_BLEND_ZERO;
    render_target_blend.BlendOp = D3D11_BLEND_OP_ADD;
    render_target_blend.SrcBlendAlpha = D3D11_BLEND_BLEND_FACTOR;
    render_target_blend.DestBlendAlpha = D3D11_BLEND_ZERO;
    render_target_blend.BlendOpAlpha = D3D11_BLEND_OP_ADD;
    uses_opaque_blend_factor = true;
  }
  constexpr UINT RGB_MASK = D3D11_COLOR_WRITE_ENABLE_RED | D3D11_COLOR_WRITE_ENABLE_GREEN | D3D11_COLOR_WRITE_ENABLE_BLUE;
  if ((render_target_blend.RenderTargetWriteMask & RGB_MASK) != 0u) {
    render_target_blend.RenderTargetWriteMask = static_cast<UINT8>(render_target_blend.RenderTargetWriteMask | D3D11_COLOR_WRITE_ENABLE_ALPHA);
  }

  // The runtime returns the same object for an identical description.
  Microsoft::WRL::ComPtr<ID3D11Device> device;
  native_context->GetDevice(device.GetAddressOf());
  Microsoft::WRL::ComPtr<ID3D11BlendState> ui_blend;
  if (FAILED(device->CreateBlendState(&blend_desc, ui_blend.GetAddressOf()))) {
    LogFailure(Failure::BLEND_CREATE, "patched blend state creation failed");
    return {};
  }

  // Native calls bypass ReShade's events, so RenoDX's tracked state still shows the game's targets. The native
  // getters above return the views actually bound (RenoDX clones included), which is exactly what is restored below.
  std::array<ID3D11RenderTargetView*, D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT> ui_rtvs = targets.rtvs;
  ui_rtvs[0] = ui_rtv.Get();
  native_context->OMSetRenderTargets(static_cast<UINT>(ui_rtvs.size()), ui_rtvs.data(), targets.dsv);
  native_context->OMSetBlendState(ui_blend.Get(), (uses_opaque_blend_factor ? OPAQUE_BLEND_FACTOR : game_blend_factor), game_sample_mask);

  if constexpr (std::is_same_v<Arguments, command_action::DrawArguments>) {
    context->cmd_list->draw(
        context->arguments.vertex_count,
        context->arguments.instance_count,
        context->arguments.first_vertex,
        context->arguments.first_instance);
  } else {
    context->cmd_list->draw_indexed(
        context->arguments.index_count,
        context->arguments.instance_count,
        context->arguments.first_index,
        context->arguments.vertex_offset,
        context->arguments.first_instance);
  }

  native_context->OMSetRenderTargets(static_cast<UINT>(targets.rtvs.size()), targets.rtvs.data(), targets.dsv);
  native_context->OMSetBlendState(game_blend.Get(), game_blend_factor, game_sample_mask);

  LogOnce(&logged.first_redirect, reshade::log::level::info,
          std::format("first redirect done: pixel shader 0x{:08X} drawn into the UI texture (RT0 DXGI_FORMAT({}) -> R16G16B16A16_FLOAT), original draw skipped",
                      pixel_hash, static_cast<uint32_t>(target_desc.Format)));
  return {.bypass = true};
}

struct UiDrawCallback {
  using DrawContext = command_action::CommandContext<command_action::DrawArguments>;
  using DrawIndexedContext = command_action::CommandContext<command_action::DrawIndexedArguments>;

  command_action::CallbackResult<DrawContext> operator()(DrawContext& context) const { return HandleDraw(&context); }
  command_action::CallbackResult<DrawIndexedContext> operator()(DrawIndexedContext& context) const { return HandleDraw(&context); }
};

// A frame without a phase end draw must not leak the phase into the next frame's pre-grade draws.
inline void OnPresent(
    reshade::api::command_queue* /*queue*/,
    reshade::api::swapchain* /*swapchain*/,
    const reshade::api::rect* /*source_rect*/,
    const reshade::api::rect* /*dest_rect*/,
    uint32_t /*dirty_rect_count*/,
    const reshade::api::rect* /*dirty_rects*/) {
  bool engaged = false;
  bool disengaged = false;
  uint32_t post_final_draws = 0u;
  {
    const std::unique_lock lock(ui_state.mutex);
    const auto& phase = ui_state.phase;
    if (phase.final_drawn && !phase.frame_has_ui) {
      engaged = !ui_state.ui_only_armed;
      ui_state.ui_only_armed = true;
    } else if (phase.final_drawn && !phase.ui_only) {
      disengaged = ui_state.ui_only_armed;
      ui_state.ui_only_armed = false;
    }
    post_final_draws = phase.post_final_draws;
    ui_state.phase = {};
  }
  shader_injection.ui_composite = 0.f;
  frame_draw_index.store(0u, std::memory_order_relaxed);
  if (engaged) {
    LogOnce(&logged.ui_only_engaged, reshade::log::level::info,
            "UI-only mode engaged: a frame reached the final pass without a UI phase, the next frame starts the phase at its first draw into the scene target or swapchain");
  }
  if (disengaged) {
    LogOnce(&logged.ui_only_disengaged, reshade::log::level::info, "UI-only mode disengaged: a frame with a scene started its UI phase on a phase start shader");
  }
  if (post_final_draws > 0u) {
    LogOnce(&logged.post_final_count, reshade::log::level::info,
            std::format("{} draw(s) after the final pass in one frame (left unchanged)", post_final_draws));
  }
}

inline void OnDestroyDevice(reshade::api::device* /*device*/) {
  ResetState();
}

static bool attached = false;

}  // namespace internal

static void Use(DWORD fdw_reason) {
  switch (fdw_reason) {
    case DLL_PROCESS_ATTACH: {
      if (internal::attached) return;
      const auto title = CurrentTitle();
      if (title == Title::UNKNOWN) return;

      int32_t enabled = 1;
      reshade::get_config_value(nullptr, internal::CONFIG_SECTION, internal::CONFIG_KEY, enabled);
      if (enabled == 0) {
        reshade::log::message(reshade::log::level::info, "telltale: ui: separation off, [renodx-telltale-dev] UiRedirect=0");
        return;
      }

      switch (title) {
        case Title::BATMAN_S1:
        case Title::BATMAN_S2:
          internal::config.phase_start_hashes = internal::BATMAN_PHASE_START_HASHES;
          internal::config.phase_end_hash = internal::BATMAN_PHASE_END_HASH;
          break;
        case Title::WALKING_DEAD_DEFINITIVE:
          internal::config.phase_start_hashes = internal::TWD_PHASE_START_HASHES;
          internal::config.phase_end_hash = internal::TWD_PHASE_END_HASH;
          break;
        case Title::UNKNOWN:
          return;
      }
      internal::attached = true;

      constexpr auto DIRECT_DRAW = renodx::utils::command_action::COMMAND_TYPE_DIRECT_DRAW;
      for (const auto hash : internal::config.phase_start_hashes) {
        renodx::utils::command_action::Register(internal::PhaseStartCallback{}, {.shader_hash = hash, .command_types = DIRECT_DRAW});
      }
      renodx::utils::command_action::Register(
          internal::PhaseStartCallback{}, {.shader_hash = internal::MASK_COMPOSITE_HASH, .command_types = DIRECT_DRAW});
      renodx::utils::command_action::Register(
          internal::FinalDrawCallback{}, {.shader_hash = internal::config.phase_end_hash, .command_types = DIRECT_DRAW});
      renodx::utils::command_action::Register(internal::UiDrawCallback{}, {.shader_hash = 0u, .command_types = DIRECT_DRAW});
      reshade::register_event<reshade::addon_event::present>(internal::OnPresent);
      reshade::register_event<reshade::addon_event::destroy_device>(internal::OnDestroyDevice);

      reshade::log::message(
          reshade::log::level::info,
          std::format("telltale: ui: separation attached ({}=1 default), phase start hashes={}, phase end 0x{:08X}", internal::CONFIG_KEY,
                      internal::config.phase_start_hashes.size(), internal::config.phase_end_hash)
              .c_str());
      break;
    }
    case DLL_PROCESS_DETACH:
      if (!internal::attached) return;
      internal::attached = false;
      reshade::unregister_event<reshade::addon_event::present>(internal::OnPresent);
      reshade::unregister_event<reshade::addon_event::destroy_device>(internal::OnDestroyDevice);
      renodx::utils::command_action::Unregister(internal::UiDrawCallback{});
      renodx::utils::command_action::Unregister(internal::FinalDrawCallback{});
      renodx::utils::command_action::Unregister(internal::PhaseStartCallback{});
      internal::ResetState();
      break;
  }
}

}  // namespace telltale::ui
