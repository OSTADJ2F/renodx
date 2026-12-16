/*
 * Copyright (C) 2026 Carlos Lopez
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include <d3d11.h>
#include <windows.h>

#include <include/reshade.hpp>

#include <array>
#include <atomic>
#include <cstdint>
#include <format>

#include "./mv_hooks.hpp"

// GPU timing of the motion vector pipeline for the "Log motion data" run (D3D11 timestamp queries, one disjoint bracket per frame, ring of GPU_RING_SIZE slots
// read GPU_RING_SIZE - 1 frames later). Present comes from another thread than the draws, so every query call runs on the render thread: the frame boundary is
// the render thread's first draw after each present (GpuFrameBoundary, called from the draw handlers so it also runs while capture is OFF). Per frame:
//   gpu_frame_us: boundary to boundary
//   gpu_main_us:  first main-pass draw to the depth-resolve drawn event (not measurable in OFF: the main pass is not identified there)
//   gpu_fill_us:  around RunFill
namespace deadrising_mv {

namespace internal {

constexpr uint32_t GPU_RING_SIZE = 4;

enum class GpuStamp : uint32_t { kFrameStart, kMainBegin, kDepthResolved, kFillEnd, kFrameEnd, kCount };

struct GpuSlot {
  ID3D11Query* disjoint;
  std::array<ID3D11Query*, static_cast<size_t>(GpuStamp::kCount)> stamps;
  uint32_t written_mask;  // bit per GpuStamp issued this frame (first call of each wins)
  uint32_t mode;  // CaptureMode the frame ran in
  bool counted;  // past the block's warm-up frames
  bool closed;  // ended, waiting to be read
};

struct GpuBucket {
  double frame_us;
  double main_us;
  double fill_us;
  uint32_t frames;
  uint32_t main_frames;
  uint32_t fill_frames;
};

struct GpuTiming {
  std::array<GpuSlot, GPU_RING_SIZE> slots;
  uint32_t current;
  bool open;  // render thread only: a frame's disjoint bracket is open
  bool queries_live;  // render thread only
  uint64_t seen_present;  // render thread only
  bool failed;
  // Present thread -> render thread.
  std::atomic<bool> armed;
  std::atomic<bool> reset_requested;
  std::atomic<uint64_t> present_count;
  std::atomic<uint32_t> next_mode;  // mode and warm-up state of the frame that starts at the next boundary
  std::atomic<bool> next_counted;
  bool disjoint_seen;
  uint32_t slots_read;
  uint32_t slots_dropped;  // not ready (or disjoint) when read
  std::array<GpuBucket, ABLATION_MODES> totals;
};
inline GpuTiming gpu_timing;

}  // namespace internal

// Render-thread hooks. No-ops outside an armed run.
inline void GpuTimestamp(ID3D11DeviceContext* context, internal::GpuStamp stamp) {
  using namespace internal;
  const uint32_t bit = 1u << static_cast<uint32_t>(stamp);
  if (!gpu_timing.armed.load(std::memory_order_relaxed) || !gpu_timing.open || context == nullptr || GetCurrentThreadId() != render_thread_id.load(std::memory_order_relaxed)) return;
  GpuSlot& slot = gpu_timing.slots[gpu_timing.current];
  if ((slot.written_mask & bit) != 0) return;
  slot.written_mask |= bit;
  context->End(slot.stamps[static_cast<size_t>(stamp)]);
}

namespace internal {

inline void ReleaseGpuQueries() {
  for (GpuSlot& slot : gpu_timing.slots) {
    if (slot.disjoint != nullptr) slot.disjoint->Release();
    for (ID3D11Query* stamp : slot.stamps) {
      if (stamp != nullptr) stamp->Release();
    }
    slot = {};
  }
  gpu_timing.open = false;
  gpu_timing.queries_live = false;
}

// Render thread, first draw event after each present: ends the open frame, reads the slot that is about to be reused and opens the next frame.
inline void GpuFrameBoundary(ID3D11DeviceContext* context) {
  const uint64_t presents = gpu_timing.present_count.load(std::memory_order_relaxed);
  if (presents == gpu_timing.seen_present) return;
  gpu_timing.seen_present = presents;
  if (gpu_timing.reset_requested.exchange(false)) {
    ReleaseGpuQueries();
    gpu_timing.totals = {};
    gpu_timing.slots_read = 0;
    gpu_timing.slots_dropped = 0;
    gpu_timing.disjoint_seen = false;
    gpu_timing.failed = false;
  }
  if (!gpu_timing.armed.load(std::memory_order_relaxed)) {
    if (gpu_timing.queries_live) ReleaseGpuQueries();
    return;
  }
  if (gpu_timing.failed) return;
  if (gpu_timing.slots[0].disjoint == nullptr) {
    ID3D11Device* device = nullptr;
    context->GetDevice(&device);
    bool created = device != nullptr;
    for (GpuSlot& slot : gpu_timing.slots) {
      constexpr D3D11_QUERY_DESC DISJOINT_DESC = {.Query = D3D11_QUERY_TIMESTAMP_DISJOINT, .MiscFlags = 0};
      constexpr D3D11_QUERY_DESC STAMP_DESC = {.Query = D3D11_QUERY_TIMESTAMP, .MiscFlags = 0};
      created = created && SUCCEEDED(device->CreateQuery(&DISJOINT_DESC, &slot.disjoint));
      for (ID3D11Query*& stamp : slot.stamps) created = created && SUCCEEDED(device->CreateQuery(&STAMP_DESC, &stamp));
    }
    if (device != nullptr) device->Release();
    if (!created) {
      ReleaseGpuQueries();
      gpu_timing.failed = true;
      reshade::log::message(reshade::log::level::warning, "deadrising: mv gpu timing query creation failed; GPU timing skipped");
      return;
    }
  }

  gpu_timing.queries_live = true;
  if (gpu_timing.open) {
    GpuSlot& slot = gpu_timing.slots[gpu_timing.current];
    context->End(slot.stamps[static_cast<size_t>(GpuStamp::kFrameEnd)]);
    context->End(slot.disjoint);
    slot.closed = true;
    gpu_timing.open = false;
  }

  const uint32_t next = (gpu_timing.current + 1) % GPU_RING_SIZE;
  GpuSlot& reuse = gpu_timing.slots[next];
  if (reuse.closed) {
    reuse.closed = false;
    gpu_timing.slots_read++;
    D3D11_QUERY_DATA_TIMESTAMP_DISJOINT disjoint = {};
    std::array<uint64_t, static_cast<size_t>(GpuStamp::kCount)> ticks = {};
    bool ready = context->GetData(reuse.disjoint, &disjoint, sizeof(disjoint), D3D11_ASYNC_GETDATA_DONOTFLUSH) == S_OK;
    for (size_t i = 0; ready && i < ticks.size(); i++) {
      if ((i == static_cast<size_t>(GpuStamp::kFrameStart) || i == static_cast<size_t>(GpuStamp::kFrameEnd) || (reuse.written_mask & (1u << i)) != 0)) {
        ready = context->GetData(reuse.stamps[i], &ticks[i], sizeof(uint64_t), D3D11_ASYNC_GETDATA_DONOTFLUSH) == S_OK;
      }
    }
    if (ready && disjoint.Disjoint != FALSE) {
      gpu_timing.disjoint_seen = true;
      ready = false;
    }
    if (!ready) {
      gpu_timing.slots_dropped++;
    } else if (reuse.counted) {
      const auto to_us = [&disjoint](uint64_t from, uint64_t to) { return static_cast<double>(to - from) * 1e6 / static_cast<double>(disjoint.Frequency); };
      GpuBucket& bucket = gpu_timing.totals[reuse.mode];
      const auto stamp_ticks = [&ticks](GpuStamp stamp) { return ticks[static_cast<size_t>(stamp)]; };
      const auto written = [&reuse](GpuStamp stamp) { return (reuse.written_mask & (1u << static_cast<uint32_t>(stamp))) != 0; };
      bucket.frame_us += to_us(stamp_ticks(GpuStamp::kFrameStart), stamp_ticks(GpuStamp::kFrameEnd));
      bucket.frames++;
      if (written(GpuStamp::kMainBegin) && written(GpuStamp::kDepthResolved)) {
        bucket.main_us += to_us(stamp_ticks(GpuStamp::kMainBegin), stamp_ticks(GpuStamp::kDepthResolved));
        bucket.main_frames++;
      }
      if (written(GpuStamp::kDepthResolved) && written(GpuStamp::kFillEnd)) {
        bucket.fill_us += to_us(stamp_ticks(GpuStamp::kDepthResolved), stamp_ticks(GpuStamp::kFillEnd));
        bucket.fill_frames++;
      }
    }
  }

  {
    gpu_timing.current = next;
    GpuSlot& slot = gpu_timing.slots[next];
    slot.mode = gpu_timing.next_mode.load(std::memory_order_relaxed);
    slot.counted = gpu_timing.next_counted.load(std::memory_order_relaxed);
    slot.written_mask = 1u << static_cast<uint32_t>(GpuStamp::kFrameStart);
    context->Begin(slot.disjoint);
    context->End(slot.stamps[static_cast<size_t>(GpuStamp::kFrameStart)]);
    gpu_timing.open = true;
  }
}

}  // namespace internal

// Draw handlers call this first: a cheap check unless a run is armed (or its queries are still live).
inline void GpuFrameBoundaryOnDraw(reshade::api::command_list* cmd_list) {
  using namespace internal;
  if (!gpu_timing.armed.load(std::memory_order_relaxed) && !gpu_timing.queries_live) return;
  const uint32_t render_thread = render_thread_id.load(std::memory_order_relaxed);
  if (render_thread == 0 || GetCurrentThreadId() != render_thread) return;
  GpuFrameBoundary(reinterpret_cast<ID3D11DeviceContext*>(cmd_list->get_native()));
}

}  // namespace deadrising_mv
