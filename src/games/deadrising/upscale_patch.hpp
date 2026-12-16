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
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <format>
#include <string>

#include "../../utils/pipeline.hpp"
#include "./exe_patches.hpp"
#include "./fsr2/ffx_fsr2.h"
#include "./mv_capture.hpp"

// Render-size scaling of the 3D scene (DeadRising.exe, x64, ImageBase 0x140000000), done on the render thread in ReShade events. Evidence:
// re\upscale\RE-UPSCALE-2026-12-16.md. The engine records SetViewport (0x68BBC0) on several worker threads, so nothing is hooked there.
// Instead, while the scene phase is active, the full-screen viewport the engine binds is replaced by {0, 0, R.w, R.h} (bind_viewports, with a
// check at draw time for redundant binds the engine skipped) and the gXfScreenScale constants (c47.zw) of the per-draw 6144-byte b0 buffers
// are scaled by R/S at unmap. The phase is scene from present until the depth resolve PS 0x074A7CBC is bound, post afterwards.
namespace deadrising_upscale {

struct RenderSize {
  uint32_t width = 0;
  uint32_t height = 0;
  bool operator==(const RenderSize&) const = default;
};

namespace internal {

constexpr uint32_t SCREEN_SIZE_OFFSET = 0x8620;
constexpr uint32_t DEPTH_RESOLVE_PS_HASH = 0x074A7CBC;
constexpr uint32_t SCENE_BUFFER_SIZE = 6144;
constexpr uint32_t SCREEN_SCALE_BYTE_OFFSET = 752;  // c47 = {gXfScreenOfs.xy, gXfScreenScale.zw}: uv = (ndc + ofs) * scale
constexpr float SCREEN_SCALE_EXPECTED = 0.5f;
constexpr float SCREEN_SCALE_EPSILON = 1e-3f;
constexpr uint32_t MAX_C47_VALUES_LOGGED = 16;
constexpr uint32_t DENSE_FRAME_LOGS = 120;
constexpr uint32_t FRAME_LOG_INTERVAL = 600;
constexpr uint32_t MAX_FRAME_LOGS = 150;
constexpr uint32_t PENDING_MAPS = 4;
constexpr uint32_t MAX_PS_SIZES = 8;
constexpr uint32_t MIN_C47_BUFFER_SIZE = SCREEN_SCALE_BYTE_OFFSET + 16;
constexpr uint32_t EVIDENCE_FRAMES = 600;
constexpr uint32_t MAX_EVIDENCE_LOGS = 300;
constexpr uint32_t MAX_VIEWPORT_LOGS = 200;
constexpr uint32_t MAX_STACK_FRAMES = 32;
constexpr uint32_t EXE_STACK_FRAMES_LOGGED = 3;
constexpr uint32_t UPSCALER_DLSS = 1;
constexpr uint32_t UPSCALER_FSR2 = 2;
constexpr uint32_t BASE_JITTER_PHASES = 8;  // DLSS Programming Guide 3.7.1.1: base phase count 8, scaled by (target / render)^2
constexpr float JITTER_CENTER = 0.5f;       // Halton(2,3) - 0.5 stays inside +-0.5 render pixels (guide 3.7.3)

enum class Phase : uint8_t { kScene, kPost };

struct PendingMap {
  uint64_t handle = 0;
  uint8_t* mapped = nullptr;
  uint32_t size = 0;
};

// Touched by the render thread only (the latch from mv_capture.hpp).
struct RenderThreadState {
  reshade::api::viewport current = {};
  bool current_valid = false;
  bool current_full_screen = false;  // the unscaled {0, 0, S.w, S.h}
  bool scaled_bound = false;         // our {0, 0, R.w, R.h} is the bound viewport
  uint64_t vs_b0 = 0;
  uint64_t ps_b0 = 0;
  bool b0_compared = false;
  std::array<uint32_t, MAX_PS_SIZES> ps_sizes = {};
  uint32_t ps_size_count = 0;
  bool ps_patch_logged = false;
  std::array<PendingMap, PENDING_MAPS> maps;
  uint32_t map_next = 0;
  std::array<std::array<uint32_t, 4>, MAX_C47_VALUES_LOGGED> c47_seen;
  uint32_t c47_seen_count = 0;
  bool viewport_event_logged = false;
  bool c47_patch_logged = false;
  float applied_jitter_x = 0.f;  // the jitter of the last scaled scene viewport, in render pixels (what the upscaler is told)
  float applied_jitter_y = 0.f;
};

inline std::atomic<bool> scaling_active = false;
inline std::atomic<float> ratio = 1.f;
inline std::atomic<Phase> phase = Phase::kScene;
inline std::atomic<uint32_t> viewports_scaled = 0;
inline std::atomic<uint32_t> rebinds_at_draw = 0;
inline std::atomic<uint32_t> full_screen_passed_post = 0;
inline std::atomic<uint32_t> c47_patched_vs = 0;
inline std::atomic<uint32_t> c47_skipped_vs = 0;
inline std::atomic<uint32_t> c47_patched_ps = 0;
inline std::atomic<uint32_t> c47_skipped_ps = 0;
inline std::atomic<uint32_t> phase_flips = 0;
inline std::atomic<uint32_t> frame_logs = 0;
inline RenderThreadState render_state;
inline thread_local bool rebinding_viewport = false;
inline std::atomic<uint32_t> presents = 0;
inline std::atomic<uint32_t> evidence_logs = 0;
inline std::atomic<uint32_t> upscaler_mode = 0;   // 0 off, UPSCALER_DLSS, UPSCALER_FSR2; set by Configure
inline std::atomic<bool> dlss_unavailable = false;  // set by upscale_dlss.hpp when DLSS cannot run (no jitter then)
inline std::atomic<bool> fsr2_unavailable = false;  // set by upscale_fsr2.hpp when FSR 2.2.1 cannot run (no jitter then)
inline std::atomic<float> upscale_sharpness_value = 0.f;  // FSR RCAS strength 0..1, set every present from the setting
inline std::atomic<float> jitter_x = 0.f;           // this frame's jitter in render pixels, +x right, +y down (like the motion vectors)
inline std::atomic<float> jitter_y = 0.f;
inline std::atomic<uint32_t> jitter_index = 0;
inline std::atomic<uint32_t> jitter_logged_mode = 0;  // the upscaler mode whose jitter setup was last logged

inline void Log(reshade::log::level level, const std::string& text) {
  reshade::log::message(level, ("deadrising: upscale " + text).c_str());
}

inline uint8_t* ExeBase() {
  return reinterpret_cast<uint8_t*>(GetModuleHandleW(nullptr));
}

inline uint32_t ExeImageSize() {
  auto* base = ExeBase();
  const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
  const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(base + dos->e_lfanew);
  return nt->OptionalHeader.SizeOfImage;
}

inline uint8_t* EnginePointer() {
  return *reinterpret_cast<uint8_t* const volatile*>(ExeBase() + deadrising_exe_patches::SRENDER_GLOBAL_RVA);
}

// %LOCALAPPDATA%\CAPCOM\DEAD RISING\config.ini [DISPLAY] Resolution=WxH, used for evidence matching before the engine object exists.
inline RenderSize ConfigScreenSize() {
  static const RenderSize size = []() {
    std::array<wchar_t, MAX_PATH> local_app_data = {};
    if (GetEnvironmentVariableW(L"LOCALAPPDATA", local_app_data.data(), static_cast<DWORD>(local_app_data.size())) == 0) return RenderSize{};
    const std::wstring path = std::wstring(local_app_data.data()) + L"\\CAPCOM\\DEAD RISING\\config.ini";
    std::array<wchar_t, 64> value = {};
    GetPrivateProfileStringW(L"DISPLAY", L"Resolution", L"", value.data(), static_cast<DWORD>(value.size()), path.c_str());
    uint32_t width = 0;
    uint32_t height = 0;
    if (swscanf_s(value.data(), L"%ux%u", &width, &height) != 2) return RenderSize{};
    return RenderSize{.width = width, .height = height};
  }();
  return size;
}

}  // namespace internal

// The engine's screen size (+0x8620/0x8624) once the sRender object exists, else the config.ini resolution.
inline RenderSize CurrentScreenSize() {
  auto* engine = internal::EnginePointer();
  if (engine != nullptr) {
    const RenderSize engine_size = {.width = *reinterpret_cast<const volatile uint32_t*>(engine + internal::SCREEN_SIZE_OFFSET),
                                    .height = *reinterpret_cast<const volatile uint32_t*>(engine + internal::SCREEN_SIZE_OFFSET + 4)};
    if (engine_size.width != 0) return engine_size;
  }
  return internal::ConfigScreenSize();
}

inline bool SizePatchActive() {
  return internal::scaling_active.load();
}

// R = round(screen / ratio) while scaling is active, else the screen size.
inline RenderSize CurrentRenderSize() {
  const RenderSize screen = CurrentScreenSize();
  if (!internal::scaling_active.load()) return screen;
  const float current_ratio = internal::ratio.load();
  return {.width = std::max(1u, static_cast<uint32_t>(std::lround(screen.width / current_ratio))),
          .height = std::max(1u, static_cast<uint32_t>(std::lround(screen.height / current_ratio)))};
}

namespace internal {

// Radical inverse of `index` in `base` (Halton sequence, index starting at 1).
inline float Halton(uint32_t index, uint32_t base) {
  float result = 0.f;
  float fraction = 1.f;
  while (index > 0) {
    fraction /= static_cast<float>(base);
    result += fraction * static_cast<float>(index % base);
    index /= base;
  }
  return result;
}

// DLSS Programming Guide 3.7.1.1: Total Phases = Base Phase Count * (Target Resolution / Render Resolution)^2 (32 at 2.0x, 18 at 1.5x, 72 at 3.0x).
inline uint32_t JitterPhaseCount() {
  const RenderSize screen = CurrentScreenSize();
  const RenderSize render = CurrentRenderSize();
  if (render.width == 0) return BASE_JITTER_PHASES;
  const double scale = static_cast<double>(screen.width) / static_cast<double>(render.width);
  return std::max(1u, static_cast<uint32_t>(std::lround(BASE_JITTER_PHASES * scale * scale)));
}

inline bool JitterWanted() {
  if (!scaling_active.load(std::memory_order_relaxed)) return false;
  const uint32_t mode = upscaler_mode.load(std::memory_order_relaxed);
  return (mode == UPSCALER_DLSS && !dlss_unavailable.load(std::memory_order_relaxed)) || (mode == UPSCALER_FSR2 && !fsr2_unavailable.load(std::memory_order_relaxed));
}

inline bool IsFullScreen(const reshade::api::viewport& viewport, const RenderSize& screen) {
  return viewport.x == 0.f && viewport.y == 0.f && viewport.width == static_cast<float>(screen.width) && viewport.height == static_cast<float>(screen.height);
}

// Binds a viewport on the render thread and records it as the current one. The thread_local flag keeps our own bind from re-entering the handler.
inline void RebindViewport(reshade::api::command_list* cmd_list, const reshade::api::viewport& viewport, bool scaled) {
  rebinding_viewport = true;
  cmd_list->bind_viewports(0, 1, &viewport);
  rebinding_viewport = false;
  render_state.current = viewport;
  render_state.current_valid = true;
  render_state.current_full_screen = !scaled;
  render_state.scaled_bound = scaled;
}

// Scene viewport {jitter, R}. The jitter is the sub-pixel camera offset of DLSS Programming Guide 3.7.2, applied as a viewport shift: +x moves
// the image right, +y down, matching the sign the upscaler is told (3.7.3: same coordinate system as the motion vectors).
inline reshade::api::viewport ScaledViewport(const reshade::api::viewport& source) {
  const RenderSize render = CurrentRenderSize();
  render_state.applied_jitter_x = jitter_x.load(std::memory_order_relaxed);
  render_state.applied_jitter_y = jitter_y.load(std::memory_order_relaxed);
  return {.x = render_state.applied_jitter_x, .y = render_state.applied_jitter_y, .width = static_cast<float>(render.width), .height = static_cast<float>(render.height), .min_depth = source.min_depth, .max_depth = source.max_depth};
}

}  // namespace internal

// bind_viewports (runs after the engine's RSSetViewports): replaces a full-screen viewport by R while in the scene phase.
inline void OnBindViewports(reshade::api::command_list* cmd_list, uint32_t first, uint32_t count, const reshade::api::viewport* viewports) {
  using namespace internal;
  if (!scaling_active.load(std::memory_order_relaxed) || rebinding_viewport || !deadrising_mv::internal::LatchRenderThread()) return;
  if (!render_state.viewport_event_logged) {
    render_state.viewport_event_logged = true;
    Log(reshade::log::level::info, std::format("bind_viewports seen on the render thread {} (first={} count={})", GetCurrentThreadId(), first, count));
  }
  if (first != 0 || count != 1) {
    render_state.current_valid = false;
    render_state.current_full_screen = false;
    render_state.scaled_bound = false;
    return;
  }
  const RenderSize screen = CurrentScreenSize();
  if (!IsFullScreen(viewports[0], screen)) {
    render_state.current = viewports[0];
    render_state.current_valid = true;
    render_state.current_full_screen = false;
    render_state.scaled_bound = false;
    return;
  }
  if (phase.load(std::memory_order_relaxed) == Phase::kPost) {
    full_screen_passed_post.fetch_add(1, std::memory_order_relaxed);
    render_state.current = viewports[0];
    render_state.current_valid = true;
    render_state.current_full_screen = true;
    render_state.scaled_bound = false;
    return;
  }
  viewports_scaled.fetch_add(1, std::memory_order_relaxed);
  RebindViewport(cmd_list, ScaledViewport(viewports[0]), true);
}

// bind_pipeline: binding the depth resolve PS ends the scene phase; a scaled viewport still bound is restored to full-screen.
inline void OnBindPipeline(reshade::api::command_list* cmd_list, reshade::api::pipeline_stage stages, reshade::api::pipeline pipeline) {
  using namespace internal;
  if (!scaling_active.load(std::memory_order_relaxed) || (stages & reshade::api::pipeline_stage::pixel_shader) == reshade::api::pipeline_stage{}) return;
  if (phase.load(std::memory_order_relaxed) != Phase::kScene || !deadrising_mv::internal::LatchRenderThread()) return;
  if (renodx::utils::pipeline::GetPipelineShaderHash(pipeline, reshade::api::pipeline_stage::pixel_shader) != DEPTH_RESOLVE_PS_HASH) return;
  phase.store(Phase::kPost, std::memory_order_relaxed);
  phase_flips.fetch_add(1, std::memory_order_relaxed);
  if (render_state.scaled_bound) {
    const RenderSize screen = CurrentScreenSize();
    RebindViewport(cmd_list,
                   {.x = 0.f, .y = 0.f, .width = static_cast<float>(screen.width), .height = static_cast<float>(screen.height), .min_depth = render_state.current.min_depth,
                    .max_depth = render_state.current.max_depth},
                   false);
  }
}

// VS and PS b0 binds, only to compare the two buffers once.
inline void OnPushDescriptors(reshade::api::command_list*, reshade::api::shader_stage stages, reshade::api::pipeline_layout, uint32_t,
                              const reshade::api::descriptor_table_update& update) {
  using namespace internal;
  if (!scaling_active.load(std::memory_order_relaxed) || update.binding != 0 || update.count == 0 || update.descriptors == nullptr
      || update.type != reshade::api::descriptor_type::constant_buffer || !deadrising_mv::internal::OnRenderThread()) {
    return;
  }
  const uint64_t buffer = static_cast<const reshade::api::buffer_range*>(update.descriptors)[0].buffer.handle;
  if ((stages & reshade::api::shader_stage::vertex) != reshade::api::shader_stage{}) render_state.vs_b0 = buffer;
  if ((stages & reshade::api::shader_stage::pixel) != reshade::api::shader_stage{}) {
    render_state.ps_b0 = buffer;
    if (buffer != 0 && render_state.ps_size_count < MAX_PS_SIZES) {
      D3D11_BUFFER_DESC desc;
      reinterpret_cast<ID3D11Buffer*>(buffer)->GetDesc(&desc);  // D3D11-only game: the ReShade handle is the native buffer
      const auto known = std::find(render_state.ps_sizes.begin(), render_state.ps_sizes.begin() + render_state.ps_size_count, desc.ByteWidth);
      if (known == render_state.ps_sizes.begin() + render_state.ps_size_count) {
        render_state.ps_sizes[render_state.ps_size_count++] = desc.ByteWidth;
        Log(reshade::log::level::info, std::format("PS b0 buffer size seen: {} bytes (buffer {:#x})", desc.ByteWidth, buffer));
      }
    }
  }
}

// draw / draw_indexed: a redundant engine SetViewport produces no bind_viewports event, so a scene-phase draw with the unscaled full-screen
// viewport still bound gets the scaled one here.
inline void OnDraw(reshade::api::command_list* cmd_list) {
  using namespace internal;
  if (!scaling_active.load(std::memory_order_relaxed) || phase.load(std::memory_order_relaxed) != Phase::kScene || !deadrising_mv::internal::LatchRenderThread()) return;
  if (render_state.current_valid && render_state.current_full_screen && !render_state.scaled_bound) {
    rebinds_at_draw.fetch_add(1, std::memory_order_relaxed);
    RebindViewport(cmd_list, ScaledViewport(render_state.current), true);
  }
  if (render_state.scaled_bound && !render_state.b0_compared && render_state.vs_b0 != 0 && render_state.ps_b0 != 0) {
    render_state.b0_compared = true;
    Log(reshade::log::level::info,
        std::format("first scene draw binding both b0: VS b0 {:#x}, PS b0 {:#x}: {}", render_state.vs_b0, render_state.ps_b0,
                    render_state.vs_b0 == render_state.ps_b0 ? "SAME buffer (c47 patch covers both stages)" : "DIFFERENT buffers (the PS copy of c47 is not patched)"));
  }
}

// map_buffer_region: remembers the mapped pointer of per-draw constant buffers while our scaled viewport is bound.
inline void OnMapBufferRegion(reshade::api::device*, reshade::api::resource resource, uint64_t, uint64_t, reshade::api::map_access, void** data) {
  using namespace internal;
  if (!scaling_active.load(std::memory_order_relaxed) || resource.handle == 0 || data == nullptr || *data == nullptr || !deadrising_mv::internal::OnRenderThread()
      || !render_state.scaled_bound) {
    return;
  }
  D3D11_BUFFER_DESC desc;
  reinterpret_cast<ID3D11Buffer*>(resource.handle)->GetDesc(&desc);  // D3D11-only game: the ReShade handle is the native buffer
  const bool ps_size = desc.ByteWidth >= MIN_C47_BUFFER_SIZE
                       && std::find(render_state.ps_sizes.begin(), render_state.ps_sizes.begin() + render_state.ps_size_count, desc.ByteWidth) != render_state.ps_sizes.begin() + render_state.ps_size_count;
  if (desc.ByteWidth != SCENE_BUFFER_SIZE && !ps_size) return;
  render_state.maps[render_state.map_next++ % PENDING_MAPS] = {.handle = resource.handle, .mapped = static_cast<uint8_t*>(*data), .size = desc.ByteWidth};
}

// unmap_buffer_region (runs before the real Unmap): scales gXfScreenScale (c47.zw) so the UV derived from the scaled viewport stays inside R.
inline void OnUnmapBufferRegion(reshade::api::device*, reshade::api::resource resource) {
  using namespace internal;
  if (!scaling_active.load(std::memory_order_relaxed) || resource.handle == 0 || !deadrising_mv::internal::OnRenderThread() || !render_state.scaled_bound) return;
  PendingMap* pending = nullptr;
  for (PendingMap& candidate : render_state.maps) {
    if (candidate.handle == resource.handle) pending = &candidate;
  }
  if (pending == nullptr) return;
  auto* c47 = reinterpret_cast<float*>(pending->mapped + SCREEN_SCALE_BYTE_OFFSET);
  const bool is_vs_size = pending->size == SCENE_BUFFER_SIZE;
  const uint32_t buffer_size = pending->size;
  *pending = {};
  const std::array<float, 4> before = {c47[0], c47[1], c47[2], c47[3]};
  if (std::fabs(std::fabs(before[2]) - SCREEN_SCALE_EXPECTED) > SCREEN_SCALE_EPSILON || std::fabs(std::fabs(before[3]) - SCREEN_SCALE_EXPECTED) > SCREEN_SCALE_EPSILON) {
    (is_vs_size ? c47_skipped_vs : c47_skipped_ps).fetch_add(1, std::memory_order_relaxed);
    std::array<uint32_t, 4> bits = {};
    std::memcpy(bits.data(), before.data(), sizeof(bits));
    for (uint32_t i = 0; i < render_state.c47_seen_count; i++) {
      if (render_state.c47_seen[i] == bits) return;
    }
    if (render_state.c47_seen_count < MAX_C47_VALUES_LOGGED) {
      render_state.c47_seen[render_state.c47_seen_count++] = bits;
      Log(reshade::log::level::info, std::format("c47 not patched (not +-0.5 scale), {}-byte buffer, distinct value: ({}, {}, {}, {})", buffer_size, before[0], before[1], before[2], before[3]));
    }
    return;
  }
  const RenderSize screen = CurrentScreenSize();
  const RenderSize render = CurrentRenderSize();
  c47[2] *= static_cast<float>(render.width) / static_cast<float>(screen.width);
  c47[3] *= static_cast<float>(render.height) / static_cast<float>(screen.height);
  (is_vs_size ? c47_patched_vs : c47_patched_ps).fetch_add(1, std::memory_order_relaxed);
  if (!is_vs_size && !render_state.ps_patch_logged) {
    render_state.ps_patch_logged = true;
    Log(reshade::log::level::info,
        std::format("first PS-size c47 patch ({} bytes): ({}, {}, {}, {}) -> ({}, {}, {}, {})", buffer_size, before[0], before[1], before[2], before[3], c47[0], c47[1],
                    before[2] * static_cast<float>(CurrentRenderSize().width) / static_cast<float>(CurrentScreenSize().width),
                    before[3] * static_cast<float>(CurrentRenderSize().height) / static_cast<float>(CurrentScreenSize().height)));
  }
  if (!render_state.c47_patch_logged) {
    render_state.c47_patch_logged = true;
    Log(reshade::log::level::info,
        std::format("first c47 patch: ({}, {}, {}, {}) -> ({}, {}, {}, {}) (S {}x{}, R {}x{})", before[0], before[1], before[2], before[3], c47[0], c47[1], c47[2], c47[3],
                    screen.width, screen.height, render.width, render.height));
  }
}

// Applies the Upscaler / Quality settings live. `mode` is 0 (off), UPSCALER_DLSS or UPSCALER_FSR2, `new_ratio` is screen / render. Off clears scaling_active, which
// returns every handler to its untouched path. The handlers read the ratio on their next call, so nothing else is needed.
inline void Configure(uint32_t mode, float new_ratio) {
  using namespace internal;
  const bool active = mode != 0;
  upscaler_mode.store(mode);
  ratio.store(active ? new_ratio : 1.f);
  scaling_active.store(active);
  const RenderSize render = CurrentRenderSize();
  Log(reshade::log::level::info, std::format("settings applied: upscaler {}, mode {}, ratio {:.4f}, R {}x{}", (mode == UPSCALER_FSR2 ? "FSR 2.2.1" : (active ? "DLSS" : "Off")), (active ? "scaling" : "inactive"), ratio.load(), render.width, render.height));
}

// Present: starts the scene phase and logs the per-frame summary (presents 1..120, then every 600th, max 150 lines).
inline void OnPresent() {
  using namespace internal;
  const uint32_t present = presents.fetch_add(1, std::memory_order_relaxed) + 1;
  phase.store(Phase::kScene, std::memory_order_relaxed);
  if (!scaling_active.load(std::memory_order_relaxed)) return;
  if (JitterWanted()) {
    const uint32_t jitter_mode = upscaler_mode.load(std::memory_order_relaxed);
    const bool fsr2 = jitter_mode == UPSCALER_FSR2;
    uint32_t phases = 0;
    uint32_t index = jitter_index.fetch_add(1, std::memory_order_relaxed);
    if (fsr2) {
      // FSR2 guide "Camera jitter": phase count and Halton(2,3) offset from the API, in unit pixel space, +x right and +y down (the guide's projection offset is
      // x = +2 jx / w, y = -2 jy / h with NDC y up, so a positive jy moves the image down: the same direction as the viewport shift applied here).
      phases = static_cast<uint32_t>(std::max(1, ffxFsr2GetJitterPhaseCount(static_cast<int32_t>(CurrentRenderSize().width), static_cast<int32_t>(CurrentScreenSize().width))));
      float offset_x = 0.f;
      float offset_y = 0.f;
      ffxFsr2GetJitterOffset(&offset_x, &offset_y, static_cast<int32_t>(index % phases), static_cast<int32_t>(phases));
      jitter_x.store(offset_x, std::memory_order_relaxed);
      jitter_y.store(offset_y, std::memory_order_relaxed);
    } else {
      phases = JitterPhaseCount();
      index = index % phases + 1;
      jitter_x.store(Halton(index, 2) - JITTER_CENTER, std::memory_order_relaxed);
      jitter_y.store(Halton(index, 3) - JITTER_CENTER, std::memory_order_relaxed);
    }
    if (jitter_logged_mode.exchange(jitter_mode) != jitter_mode) {
      Log(reshade::log::level::info, std::format("jitter enabled ({}): Halton(2,3) - 0.5, {} phases ({}), applied as a scene viewport offset in render pixels", (fsr2 ? "FSR 2.2.1" : "DLSS"), phases,
                                                (fsr2 ? "ffxFsr2GetJitterPhaseCount" : "8 * (S/R)^2")));
    }
  } else {
    jitter_x.store(0.f, std::memory_order_relaxed);
    jitter_y.store(0.f, std::memory_order_relaxed);
  }
  const uint32_t scaled = viewports_scaled.exchange(0);
  const uint32_t rebinds = rebinds_at_draw.exchange(0);
  const uint32_t post_full = full_screen_passed_post.exchange(0);
  const uint32_t patched_vs = c47_patched_vs.exchange(0);
  const uint32_t skipped_vs = c47_skipped_vs.exchange(0);
  const uint32_t patched_ps = c47_patched_ps.exchange(0);
  const uint32_t skipped_ps = c47_skipped_ps.exchange(0);
  const uint32_t flips = phase_flips.exchange(0);
  if ((present > DENSE_FRAME_LOGS && present % FRAME_LOG_INTERVAL != 0) || frame_logs.load() >= MAX_FRAME_LOGS) return;
  frame_logs.fetch_add(1);
  const RenderSize render = CurrentRenderSize();
  Log(reshade::log::level::info,
      std::format("frame present={}: scaled viewports={} rebinds at draw={} full-screen passed in post={} c47 patched VS-size={} PS-size={} skipped VS-size={} PS-size={} phase flips={}; R {}x{}", present, scaled,
                  rebinds, post_full, patched_vs, patched_ps, skipped_vs, skipped_ps, flips, render.width, render.height));
}

// Logs the D3D11 viewport of the first draw of a kind (HUD pixel shader, main pass) each time it changes, up to MAX_VIEWPORT_LOGS lines per
// kind. It shows what viewport that camera ended up with.
inline void LogDrawViewport(reshade::api::command_list* cmd_list, const char* what, std::atomic<uint32_t>* logged, std::atomic<uint64_t>* last_key) {
  using namespace internal;
  if (logged->load(std::memory_order_relaxed) >= MAX_VIEWPORT_LOGS) return;
  if (cmd_list->get_device()->get_api() != reshade::api::device_api::d3d11) return;
  UINT count = 1;
  D3D11_VIEWPORT viewport = {};
  reinterpret_cast<ID3D11DeviceContext*>(cmd_list->get_native())->RSGetViewports(&count, &viewport);
  const uint64_t key = (static_cast<uint64_t>(viewport.Width) << 40) ^ (static_cast<uint64_t>(viewport.Height) << 20) ^ static_cast<uint64_t>(viewport.TopLeftX)
                       ^ (static_cast<uint64_t>(viewport.TopLeftY) << 10);
  if (last_key->exchange(key) == key) return;
  logged->fetch_add(1);
  const RenderSize screen = CurrentScreenSize();
  const RenderSize render = CurrentRenderSize();
  Log(reshade::log::level::info,
      std::format("viewport present={} first {} draw: x={} y={} w={} h={} (screen {}x{}, R {}x{})", presents.load(std::memory_order_relaxed), what,
                  viewport.TopLeftX, viewport.TopLeftY, viewport.Width, viewport.Height, screen.width, screen.height, render.width, render.height));
}

inline std::atomic<uint32_t> hud_viewport_logs = 0;
inline std::atomic<uint64_t> hud_viewport_key = 0;
inline std::atomic<uint32_t> main_viewport_logs = 0;
inline std::atomic<uint64_t> main_viewport_key = 0;

// Draw of the HUD pixel shader 0xB386E93D (on_draw).
inline void OnHudDraw(reshade::api::command_list* cmd_list) {
  LogDrawViewport(cmd_list, "HUD (PS 0xB386E93D)", &hud_viewport_logs, &hud_viewport_key);
}

// Opaque main-pass draw (called from the motion vector target code, first of each frame).
inline void OnMainPassDraw(reshade::api::command_list* cmd_list) {
  LogDrawViewport(cmd_list, "main-pass", &main_viewport_logs, &main_viewport_key);
}

// Evidence: logs each 2D texture whose size equals the screen size, the config.ini size or R, with the first exe frames of the creating
// stack as RVAs. Active while scaling is installed and for the first EVIDENCE_FRAMES presents.
inline void OnCreateResource(const reshade::api::resource_desc& desc) {
  using namespace internal;
  const bool scaling = scaling_active.load();
  if (!scaling && presents.load(std::memory_order_relaxed) >= EVIDENCE_FRAMES) return;
  if (desc.type != reshade::api::resource_type::texture_2d) return;

  const RenderSize size = {.width = desc.texture.width, .height = desc.texture.height};
  const RenderSize screen = CurrentScreenSize();
  const RenderSize render = CurrentRenderSize();
  const bool matches_r = scaling && size == render && render != screen;
  if (!matches_r && size != screen && size != ConfigScreenSize()) return;
  if (evidence_logs.fetch_add(1) >= MAX_EVIDENCE_LOGS) return;

  std::array<void*, MAX_STACK_FRAMES> frames = {};
  const USHORT frame_count = RtlCaptureStackBackTrace(0, static_cast<DWORD>(frames.size()), frames.data(), nullptr);
  const auto image_start = reinterpret_cast<uintptr_t>(ExeBase());
  const uintptr_t image_end = image_start + ExeImageSize();
  std::string stack_text;
  uint32_t exe_frames = 0;
  for (USHORT i = 0; i < frame_count && exe_frames < EXE_STACK_FRAMES_LOGGED; i++) {
    const auto address = reinterpret_cast<uintptr_t>(frames[i]);
    if (address < image_start || address >= image_end) continue;
    stack_text += std::format(" {:#x}", address - image_start);
    exe_frames++;
  }
  Log(reshade::log::level::info,
      std::format("evidence create_resource {}x{} format={} samples={} levels={} usage={:#x} flags={:#x} {} present={} exe_rva_stack:{}", size.width,
                  size.height, static_cast<uint32_t>(desc.texture.format), desc.texture.samples, desc.texture.levels,
                  static_cast<uint32_t>(desc.usage), static_cast<uint32_t>(desc.flags), (matches_r ? "==R" : "==screen"),
                  presents.load(std::memory_order_relaxed), stack_text));
}

}  // namespace deadrising_upscale
