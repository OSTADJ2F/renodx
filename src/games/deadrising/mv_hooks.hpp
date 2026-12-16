/*
 * Copyright (C) 2026 Carlos Lopez
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include <windows.h>

#include <intrin.h>

#include <include/reshade.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <format>
#include <string>
#include <system_error>
#include <utility>

#include "../../utils/minhook.hpp"

// Worker-thread half of the motion vector capture (DeadRising.exe, x64, ImageBase 0x140000000), plus the "Log motion data"
// diagnostic switch. Independent of the game's Motion Blur option.
//
// SetupNodeConstants RVA 0x6B2F00 (rcx = node, rdx = render state, r8 = unknown pointer-sized arg) runs on four worker threads.
// It reads the node's world at [n+0xB0] and previous world at [n+0xB80] (4x4 floats each) and the spawn counter at [n+0xC30].
// The hook records each node's world and previous world, converted to the transposed 3x4 constant-buffer layout, in a lock-free
// two-generation table. The render thread (mv_capture.hpp) looks nodes up by value; the generation flips at present.
namespace deadrising_mv {

enum class DrawClass { kNone, kStatic, kTextureSkinned, kConstantPalette };

struct DrawMotion {
  DrawClass cls = DrawClass::kNone;
  // For kConstantPalette: previous world in the transposed 3x4 layout, after the spawn rule (current world when invalid).
  float prev_joint0[12] = {};
  bool prev_valid = false;
};

namespace internal {

constexpr uint32_t SETUP_NODE_CONSTANTS_RVA = 0x6B2F00;
constexpr uint32_t WORLD_OFFSET = 0xB0;
constexpr uint32_t PREV_WORLD_OFFSET = 0xB80;
constexpr uint32_t SPAWN_COUNTER_OFFSET = 0xC30;
constexpr uint32_t MAX_WORKER_THREADS = 8;
constexpr uint32_t NODES_PER_THREAD = 1024;  // per generation
constexpr uint32_t NODE_INDEX_SLOTS = 2 * MAX_WORKER_THREADS * NODES_PER_THREAD;  // load factor <= 50%
constexpr float MATCH_TOLERANCE = 1e-4f;
constexpr uint32_t ARMED_PRESENTS = 900;
constexpr uint32_t ABLATION_MODES = 6;  // CaptureMode values; ARMED_PRESENTS / AB_BLOCK_PRESENTS blocks = 5 per mode
constexpr const char* CAPTURE_LOG_PATH = R"(C:\Stuff\RenoDX\deadrising\re\velocity\runtime\mvcap.txt)";

// Translation first: it rejects almost every non-matching node on the first compare.
constexpr std::array<uint32_t, 12> COMPARE_ORDER = {3, 7, 11, 0, 1, 2, 4, 5, 6, 8, 9, 10};
constexpr std::array<float, 12> IDENTITY_3X4 = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};

enum class OneShot : uint32_t {
  kHooks,
  kNodeSetup,
  kNodeTableFull,
  kRenderThread,
  kMapPointer,
  kVsB0Bind,
  kMaterialDraw,
  kCamera,
  kT0Captured,
  kRingAdvance,
  kMsaa,
  kMaterialPipeline,
  kVsRecordsFull,
  kSkippedUsesPrev,
  kFirstB0Write,
  kCameraReset,
  kMvTarget,
  kMvRtv1,
  kMvRtvCount,
  kMvT2,
  kMvVerifyFirst,
  kMvVerifyLater,
  kMvBlended,
  kMvEvidence,
  kMvDepthWriter,
  kMvDepthVerify,
  kMvFillCreated,
  kMvFillMath,
  kMvFillNoDepth,
  kMvFillSkipped,
  kMvFillFailed,
  kMvDebugDrawn,
  kMvDebugFailed,
  kCount,
};

using SetupNodeConstantsFn = uint64_t (*)(void* node, void* state, void* arg3);
inline SetupNodeConstantsFn original_setup_node_constants = nullptr;

struct NodeRecord {
  float world[12];
  float prev_world[12];
  bool prev_valid;
};

// Each worker thread appends to its own record array per generation: no index, no shared atomics. The owner writes the record, then
// publishes (epoch << 32) | count with release. The render thread builds one index over the completed generation at frame swap.
struct alignas(64) WorkerNodes {
  std::atomic<uint32_t> thread_id;
  std::atomic<uint32_t> setups;  // monotonic, written only by the owner
  std::array<uint32_t, 2> local_epoch;
  std::array<uint32_t, 2> count;
  std::array<std::atomic<uint64_t>, 2> published;
  std::array<std::array<NodeRecord, NODES_PER_THREAD>, 2> records;
};

inline std::array<WorkerNodes, MAX_WORKER_THREADS> worker_nodes;
inline std::atomic<uint32_t> worker_count = 0;
inline thread_local int32_t worker_slot = -1;
inline thread_local bool worker_slot_tried = false;
inline std::array<std::atomic<uint32_t>, 2> node_epochs = {1, 1};
inline std::atomic<uint32_t> node_generation = 0;
// Render thread only: slot = worker * NODES_PER_THREAD + record + 1 (0 empty), over the generation before node_generation.
inline std::array<uint32_t, NODE_INDEX_SLOTS> node_index;
inline std::atomic<uint32_t> node_setups_last_frame = 0;

inline std::array<std::atomic<bool>, static_cast<size_t>(OneShot::kCount)> one_shot_seen;

// capture_active is the single flag every hot path tests: capture runs while enabled (or armed for diagnostics) unless MSAA
// disabled the feature.
inline std::atomic<uint32_t> render_thread_id = 0;
inline std::atomic<bool> capture_active = false;
inline std::atomic<bool> capture_enabled = false;
inline std::atomic<bool> msaa_disabled = false;
inline std::atomic<uint32_t> armed_presents = 0;
inline std::atomic<bool> arm_requested = false;
// Present only bumps frame_signal; the render thread swaps frame state on its first event after the value changes.
inline std::atomic<uint64_t> frame_signal = 0;
inline std::atomic<uint64_t> activation_count = 0;
inline std::atomic<bool> arm_open_pending = false;
inline std::atomic<bool> palette_lines_enabled = false;
inline std::atomic<bool> ab_warmup = false;  // ablation: the current frame is one of a block's first frames, kept out of the log
inline std::atomic<bool> ab_off = false;  // ablation measurement: capture forced off during OFF blocks

// Ablation modes, cycled per block while the log is armed (see mv_capture.hpp). kFull is the normal behavior.
// kFull: everything, diagnostics on. kFullNoDiag: production. kNoFill: no fill pass. kNoRtv1: capture and b0 writes, no RTV1 work (bind, clear, blend query, t2 push) and no fill.
// kCaptureOnly: capture only (no b0 writes, no RTV1, no fill). kOff: feature fully inactive.
enum class CaptureMode : uint32_t { kFull, kFullNoDiag, kNoFill, kNoRtv1, kCaptureOnly, kOff };
inline std::atomic<CaptureMode> capture_mode = CaptureMode::kFull;

template <typename... Args>
inline void LogOnce(OneShot which, std::format_string<Args...> format, Args&&... args) {
  auto& seen = one_shot_seen[static_cast<size_t>(which)];
  if (seen.load(std::memory_order_relaxed) || seen.exchange(true, std::memory_order_relaxed)) return;
  const std::string text = "deadrising: mv " + std::format(format, std::forward<Args>(args)...);
  reshade::log::message(reshade::log::level::info, text.c_str());
}

inline void UpdateCaptureActive() {
  const bool wanted = capture_enabled.load() || armed_presents.load() != 0;
  const bool now_active = wanted && !msaa_disabled.load() && !ab_off.load();
  const bool was_active = capture_active.exchange(now_active, std::memory_order_relaxed);
  if (now_active && !was_active) {
    // The render thread resets its frame state (nothing from before counts as the previous frame).
    activation_count.fetch_add(1, std::memory_order_relaxed);
    frame_signal.fetch_add(1, std::memory_order_relaxed);
  }
}

// Value compare with tolerance; -0 and +0 are equal, NaN never matches.
inline bool Close12(const float* a, const float* b) {
  for (const uint32_t i : COMPARE_ORDER) {
    if (!(std::fabs(a[i] - b[i]) <= MATCH_TOLERANCE)) return false;
  }
  return true;
}

inline bool AnyNonZero(const float* values, size_t count) {
  return std::any_of(values, values + count, [](float value) { return value != 0.f; });
}

// Nodes are indexed by their translation quantized to 1/16 unit (co-located nodes share a chain; the tolerance compare disambiguates).
// Cells are centered on multiples of 1/16 (values on the grid are common), so +-tolerance rarely straddles a cell edge.
inline int32_t TranslationCell(float value) {
  return static_cast<int32_t>(std::clamp(std::floor(value * 16.f + 0.5f), -2e9f, 2e9f));
}

inline uint32_t HashCells(int32_t x, int32_t y, int32_t z) {
  uint64_t hash = 0xCBF29CE484222325ull;
  for (const int32_t cell : {x, y, z}) {
    hash = (hash ^ static_cast<uint32_t>(cell)) * 0x100000001B3ull;
  }
  return static_cast<uint32_t>(hash ^ (hash >> 32));
}

inline uint64_t HookSetupNodeConstants(void* node, void* state, void* arg3) {
  if (!capture_active.load(std::memory_order_relaxed) || node == nullptr) {
    return original_setup_node_constants(node, state, arg3);
  }
  if (!worker_slot_tried) {
    worker_slot_tried = true;
    const uint32_t slot = worker_count.fetch_add(1, std::memory_order_relaxed);
    if (slot < MAX_WORKER_THREADS) {
      worker_slot = static_cast<int32_t>(slot);
      worker_nodes[slot].thread_id.store(GetCurrentThreadId(), std::memory_order_relaxed);
    }
    LogOnce(OneShot::kNodeSetup, "first SetupNodeConstants call, thread {} (worker slot {})", GetCurrentThreadId(), slot);
  }
  if (worker_slot < 0) return original_setup_node_constants(node, state, arg3);

  WorkerNodes& mine = worker_nodes[worker_slot];
  mine.setups.store(mine.setups.load(std::memory_order_relaxed) + 1, std::memory_order_relaxed);
  const uint32_t generation = node_generation.load(std::memory_order_relaxed);
  const uint32_t epoch = node_epochs[generation].load(std::memory_order_relaxed);
  if (mine.local_epoch[generation] != epoch) {
    mine.local_epoch[generation] = epoch;
    mine.count[generation] = 0;
  }
  const uint32_t index = mine.count[generation];
  if (index >= NODES_PER_THREAD) {
    LogOnce(OneShot::kNodeTableFull, "worker node table full ({} records per thread and generation); further nodes are dropped this frame", NODES_PER_THREAD);
    return original_setup_node_constants(node, state, arg3);
  }
  mine.count[generation] = index + 1;

  const auto* bytes = static_cast<const uint8_t*>(node);
  const auto* world = reinterpret_cast<const float*>(bytes + WORLD_OFFSET);
  const auto* prev_world = reinterpret_cast<const float*>(bytes + PREV_WORLD_OFFSET);
  const uint32_t spawn_counter = *reinterpret_cast<const uint32_t*>(bytes + SPAWN_COUNTER_OFFSET);

  const bool prev_all_zero = !AnyNonZero(prev_world, 16);
  const bool prev_translation_zero = prev_world[12] == 0.f && prev_world[13] == 0.f && prev_world[14] == 0.f;
  const bool world_translation_set = world[12] != 0.f || world[13] != 0.f || world[14] != 0.f;
  const bool spawned = prev_all_zero || (prev_translation_zero && world_translation_set) || spawn_counter != 0;

  NodeRecord& record = mine.records[generation][index];
  // The cbuffer rows are the node's columns (translation in .w).
  const auto to_transposed_3x4 = [](const float* matrix, float* out) {
    for (uint32_t row = 0; row < 3; row++) {
      for (uint32_t column = 0; column < 4; column++) {
        out[row * 4 + column] = matrix[column * 4 + row];
      }
    }
  };
  to_transposed_3x4(world, record.world);
  to_transposed_3x4(spawned ? world : prev_world, record.prev_world);
  record.prev_valid = !spawned;

  mine.published[generation].store((static_cast<uint64_t>(epoch) << 32) | (index + 1), std::memory_order_release);
  return original_setup_node_constants(node, state, arg3);
}

// Records published for a generation (all workers).
inline uint32_t CountNodes(uint32_t generation) {
  const uint32_t workers = std::min(worker_count.load(std::memory_order_relaxed), MAX_WORKER_THREADS);
  const uint32_t epoch = node_epochs[generation].load(std::memory_order_relaxed);
  uint32_t total = 0;
  for (uint32_t worker = 0; worker < workers; worker++) {
    const uint64_t published = worker_nodes[worker].published[generation].load(std::memory_order_acquire);
    if (static_cast<uint32_t>(published >> 32) == epoch) total += std::min(static_cast<uint32_t>(published), NODES_PER_THREAD);
  }
  return total;
}

// Builds a lookup index over a generation's published records (render thread). Returns the record count.
inline uint32_t BuildNodeIndex(uint32_t generation, std::array<uint32_t, NODE_INDEX_SLOTS>* index) {
  index->fill(0);
  const uint32_t workers = std::min(worker_count.load(std::memory_order_relaxed), MAX_WORKER_THREADS);
  const uint32_t epoch = node_epochs[generation].load(std::memory_order_relaxed);
  uint32_t total = 0;
  for (uint32_t worker = 0; worker < workers; worker++) {
    const WorkerNodes& nodes = worker_nodes[worker];
    const uint64_t published = nodes.published[generation].load(std::memory_order_acquire);
    if (static_cast<uint32_t>(published >> 32) != epoch) continue;
    const uint32_t count = std::min(static_cast<uint32_t>(published), NODES_PER_THREAD);
    for (uint32_t i = 0; i < count; i++) {
      const float* world = nodes.records[generation][i].world;
      uint32_t slot = HashCells(TranslationCell(world[3]), TranslationCell(world[7]), TranslationCell(world[11])) & (NODE_INDEX_SLOTS - 1);
      while ((*index)[slot] != 0) slot = (slot + 1) & (NODE_INDEX_SLOTS - 1);
      (*index)[slot] = worker * NODES_PER_THREAD + i + 1;
    }
    total += count;
  }
  return total;
}

// Index over the generation workers are still filling: built lazily on the first miss of a frame, rebuilt only when that generation grew.
inline std::array<uint32_t, NODE_INDEX_SLOTS> late_index;
inline uint32_t late_indexed_total = 0;
inline bool late_index_valid = false;
inline uint32_t late_index_builds = 0;

constexpr uint32_t MAX_LATE_BUILDS_PER_FRAME = 4;

struct NodeLookup {
  uint32_t probes;
  bool multi_cell;  // the match tolerance straddled a cell edge on some axis, so several cells were probed
  bool used_fallback;  // the index missed and the generation still being filled was searched
  bool fallback_hit;
};

// Looks the node up in the index of the completed generation (every cell the translation +-tolerance can fall in); on a miss, searches
// the late index of the generation workers are still filling. The record stays valid until its generation is recycled at the second
// present after it.
inline const NodeRecord* FindNode(const float* joint0, NodeLookup* lookup) {
  const uint32_t current = node_generation.load(std::memory_order_relaxed);
  const std::array<float, 3> translation = {joint0[3], joint0[7], joint0[11]};
  std::array<int32_t, 3> low_cell;
  std::array<int32_t, 3> high_cell;
  for (uint32_t axis = 0; axis < 3; axis++) {
    low_cell[axis] = TranslationCell(translation[axis] - MATCH_TOLERANCE);
    high_cell[axis] = TranslationCell(translation[axis] + MATCH_TOLERANCE);
    lookup->multi_cell |= low_cell[axis] != high_cell[axis];
  }
  const auto search = [&](const std::array<uint32_t, NODE_INDEX_SLOTS>& index, uint32_t generation) -> const NodeRecord* {
    for (uint32_t combination = 0; combination < 8; combination++) {
      const bool use_high_x = (combination & 1) != 0;
      const bool use_high_y = (combination & 2) != 0;
      const bool use_high_z = (combination & 4) != 0;
      // A high pick on an axis whose two cells agree repeats another combination.
      if ((use_high_x && low_cell[0] == high_cell[0]) || (use_high_y && low_cell[1] == high_cell[1]) || (use_high_z && low_cell[2] == high_cell[2])) continue;
      uint32_t slot = HashCells(use_high_x ? high_cell[0] : low_cell[0], use_high_y ? high_cell[1] : low_cell[1], use_high_z ? high_cell[2] : low_cell[2]) &
                      (NODE_INDEX_SLOTS - 1);
      for (uint32_t probe = 0; probe < NODE_INDEX_SLOTS; probe++) {
        lookup->probes++;
        const uint32_t value = index[slot];
        if (value == 0) break;
        const NodeRecord& record = worker_nodes[(value - 1) / NODES_PER_THREAD].records[generation][(value - 1) % NODES_PER_THREAD];
        if (Close12(joint0, record.world)) return &record;
        slot = (slot + 1) & (NODE_INDEX_SLOTS - 1);
      }
    }
    return nullptr;
  };

  if (const NodeRecord* found = search(node_index, 1 - current)) return found;

  lookup->used_fallback = true;
  if (late_index_builds < MAX_LATE_BUILDS_PER_FRAME) {
    const uint32_t total = CountNodes(current);
    if (!late_index_valid || total > late_indexed_total) {
      late_indexed_total = BuildNodeIndex(current, &late_index);
      late_index_valid = true;
      late_index_builds++;
    }
  }
  if (!late_index_valid) return nullptr;
  const NodeRecord* found = search(late_index, current);
  lookup->fallback_hit = found != nullptr;
  return found;
}

}  // namespace internal

// Counts from the last completed frame, for the debug UI.
inline uint32_t NodeSetupsLastFrame() {
  return internal::node_setups_last_frame.load(std::memory_order_relaxed);
}

// Turns the capture layer on for the feature that consumes it (later tasks). Diagnostics arm it independently.
inline void SetEnabled(bool enabled) {
  internal::capture_enabled.store(enabled);
  internal::UpdateCaptureActive();
}

// Per-object palette lines in the log change the timing; they stay off unless asked for.
inline void SetPaletteLines(bool enabled) {
  internal::palette_lines_enabled.store(enabled);
}

// Button action: logs the next ARMED_PRESENTS frames to CAPTURE_LOG_PATH. The render thread opens the file at the next present.
inline void Arm() {
  internal::arm_requested.store(true);
}

// Installs the node hook once (first present).
inline void InstallHooks() {
  static bool installed = false;
  if (installed) return;
  installed = true;

  constexpr std::array<uint8_t, 9> PROLOGUE = {0x48, 0x8B, 0xC4, 0x48, 0x89, 0x58, 0x20, 0x56, 0x57};
  auto* address = reinterpret_cast<uint8_t*>(GetModuleHandleW(nullptr)) + internal::SETUP_NODE_CONSTANTS_RVA;
  MEMORY_BASIC_INFORMATION info;
  const bool readable = VirtualQuery(address, &info, sizeof(info)) != 0 && info.State == MEM_COMMIT && (info.Protect & (PAGE_NOACCESS | PAGE_GUARD)) == 0;
  if (!readable || std::memcmp(address, PROLOGUE.data(), PROLOGUE.size()) != 0) {
    reshade::log::message(reshade::log::level::warning,
                          std::format("deadrising: mv hook SetupNodeConstants skipped at RVA {:#x}: prologue bytes differ", internal::SETUP_NODE_CONSTANTS_RVA).c_str());
    return;
  }

  try {
    renodx::utils::minhook::Initialize();
  } catch (const std::system_error& error) {
    // Another module in this process may already own the MinHook instance.
    if (error.code().value() != MH_ERROR_ALREADY_INITIALIZED) {
      reshade::log::message(reshade::log::level::warning, std::format("deadrising: mv MinHook init failed: {}", error.what()).c_str());
      return;
    }
  }
  try {
    const renodx::utils::minhook::Function function(reinterpret_cast<internal::SetupNodeConstantsFn>(address), internal::HookSetupNodeConstants,
                                                    &internal::original_setup_node_constants);
    renodx::utils::minhook::Create(function);
    renodx::utils::minhook::Enable(function);
    internal::LogOnce(internal::OneShot::kHooks, "hook SetupNodeConstants installed at RVA {:#x}", internal::SETUP_NODE_CONSTANTS_RVA);
  } catch (const std::exception& error) {
    reshade::log::message(reshade::log::level::warning,
                          std::format("deadrising: mv hook SetupNodeConstants failed at RVA {:#x}: {}", internal::SETUP_NODE_CONSTANTS_RVA, error.what()).c_str());
  }
}

}  // namespace deadrising_mv
