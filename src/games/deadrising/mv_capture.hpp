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
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <format>
#include <bit>
#include <shared_mutex>
#include <span>
#include <string>
#include <string_view>
#include <system_error>

#include "../../utils/data.hpp"
#include "../../utils/pipeline.hpp"
#include "../../utils/state.hpp"
#include "./mv_gpu_timing.hpp"
#include "./mv_hooks.hpp"

// Render-thread half of the motion vector capture. All D3D11 draws come from one thread on the immediate context, and each
// draw's VS b0 is its own 6144-byte dynamic buffer: Map(WRITE_DISCARD), Unmap, bind at VS b0, draw. The few constants needed are
// read at unmap (the mapped memory is write-combined, so reads are kept to c51..c53, c271 and, until a frame has its camera,
// c0..c3). The draw event then classifies the draw, looks constant-palette objects up in the node table (mv_hooks.hpp) and
// publishes the result through MotionForDraw. Handlers early-out on one relaxed atomic load while capture is inactive.
namespace deadrising_mv {

namespace internal {

// A material VS is found at runtime: its b0 cbuffer has gXfViewProj at byte 0, gXfJointWorld at 816 (c51) and gXfMatrixMapFactor at
// 4336 (c271) in the DXBC reflection (RDEF). Whether gXfViewProj is actually read (D3D_SVF_USED) decides if the VS may vote for the
// frame camera. See mv/VS_SET.md.
constexpr uint32_t VIEW_PROJ_BYTE_OFFSET = 0;
constexpr uint32_t JOINT_WORLD_BYTE_OFFSET = 51 * 16;
constexpr uint32_t MAP_FACTOR_BYTE_OFFSET = 271 * 16;
// Unwritten previous-frame slots of the material b0 that the addon fills at unmap (declared by every material VS, read only by the game's velocity pass).
constexpr uint32_t PREV_WORLD_BYTE_OFFSET = 32 * 16;
constexpr uint32_t PREV_VIEW_PROJ_BYTE_OFFSET = 43 * 16;
constexpr uint32_t TEST_PARAM_BYTE_OFFSET = 49 * 16;
// The velocity pass reads gXfVelocityFactor (c287); the main pass VS that also read the three slots above are not skipped.
constexpr uint32_t VELOCITY_FACTOR_BYTE_OFFSET = 287 * 16;
constexpr float CAMERA_RESET_DISTANCE = 200.f;
constexpr float CAMERA_RESET_DEGREES = 30.f;
constexpr uint32_t SVF_USED = 2;
constexpr uint32_t MAX_VS_RECORDS = 64;
constexpr uint32_t AB_BLOCK_PRESENTS = 30;
constexpr uint32_t CAMERA_LEADER_MIN_VOTES = 64;
constexpr uint32_t AB_DISCARD_FRAMES = 2;
constexpr uint32_t MAX_CAMERA_CANDIDATES = 4;
constexpr uint32_t MAX_DIAG_CANDIDATES = 32;  // candidate table size while candidate_diag is set (nothing is evicted)
constexpr uint32_t MAX_CANDIDATE_TARGETS = 3;
constexpr uint32_t MAX_CANDIDATE_LOG_CANDIDATES = 6;
constexpr uint32_t MAX_CANDIDATE_LOG_LINES = 400;

struct PipelineMaterial {
  bool view_proj_used;
  bool is_velocity_vs;  // the VS reads gXfVelocityFactor (the game's own velocity pass): its b0 is left alone
};

// Largest |D - I| of any delta written since the log was armed; logged when the armed run finishes.
inline std::atomic<float> delta_max_deviation = 0.f;

// out = prev * inverse(cur) for two affine 3x4 row-major matrices ([R|t] rows). Returns false and leaves out alone if cur's 3x3 is singular (|det| < 1e-8).
inline bool ComposeDelta(const float* prev, const float* cur, float* out) {
  const float a = cur[0], b = cur[1], c = cur[2], d = cur[4], e = cur[5], f = cur[6], g = cur[8], h = cur[9], i = cur[10];
  const float cof00 = e * i - f * h, cof01 = f * g - d * i, cof02 = d * h - e * g;
  const float det = a * cof00 + b * cof01 + c * cof02;
  if (!(std::fabs(det) >= 1e-8f)) return false;
  const float inv_det = 1.f / det;
  const float inv[9] = {cof00 * inv_det, (c * h - b * i) * inv_det, (b * f - c * e) * inv_det,
                        cof01 * inv_det, (a * i - c * g) * inv_det, (c * d - a * f) * inv_det,
                        cof02 * inv_det, (b * g - a * h) * inv_det, (a * e - b * d) * inv_det};
  const float inv_t[3] = {-(inv[0] * cur[3] + inv[1] * cur[7] + inv[2] * cur[11]), -(inv[3] * cur[3] + inv[4] * cur[7] + inv[5] * cur[11]),
                          -(inv[6] * cur[3] + inv[7] * cur[7] + inv[8] * cur[11])};
  for (uint32_t row = 0; row < 3; row++) {
    const float* p = prev + row * 4;
    for (uint32_t col = 0; col < 3; col++) out[row * 4 + col] = p[0] * inv[col] + p[1] * inv[3 + col] + p[2] * inv[6 + col];
    out[row * 4 + 3] = p[0] * inv_t[0] + p[1] * inv_t[1] + p[2] * inv_t[2] + p[3];
  }
  return true;
}

constexpr uint64_t DRAW_BUFFER_SIZE = 6144;
constexpr uint32_t CAMERA_OFFSET = 0;
constexpr uint32_t JOINT0_OFFSET = 51 * 16;
constexpr uint32_t MAP_FACTOR_OFFSET = 271 * 16;
constexpr uint32_t PENDING_MAPS = 4;
constexpr uint32_t CONSTANT_RING_SIZE = 16;
constexpr uint32_t VS_CACHE_SIZE = 64;
constexpr uint32_t MAX_PALETTE_LINES_PER_FRAME = 8;
constexpr float PALETTE_LINE_MIN_DELTA = 1.f;

// A draw buffer mapped while a material VS is bound, waiting for its unmap.
struct PendingMap {
  uint64_t handle;
  void* mapped;
};

// Constants read at unmap, kept in a small ring: a buffer is bound and drawn right after its unmap.
struct BufferEntry {
  uint64_t handle;
  uint64_t unmap_vs_pipeline;  // VS pipeline bound when the buffer was unmapped (diagnostics)
  float joint0[12];
  float map_factor[4];
  float camera[16];
  bool has_camera;  // camera was read at unmap (only every 8th eligible buffer is)
  bool map_factor_set;
  bool palette_set;
  const NodeRecord* node;  // constant-palette match, nullptr otherwise
  DrawMotion motion;  // classified at unmap, where the previous-frame constants are written
};

struct VsCacheEntry {
  uint64_t pipeline;
  uint32_t epoch;
  int32_t record;  // index into vs_records, -1 for a non-material VS
};

struct FrameStats {
  uint32_t material_draws;
  uint32_t no_ps_draws;
  uint32_t static_draws;
  uint32_t skinned_draws;
  uint32_t palette_hits;
  uint32_t palette_misses;
  uint32_t spawn_invalid;
  uint32_t unassociated_draws;
  uint32_t prev_writes;
  uint32_t delta_nonidentity;  // gXfPrevWorld deltas written that differ from identity
  uint32_t skipped_uses_prev;
  uint32_t rtv1_rebinds;
  uint32_t blend_queries;  // OMGetBlendState calls for main-pass draws
  uint32_t rtv1_verified;  // sampled main-pass draws whose native slot 1 is the MV RTV
  uint32_t rtv1_unbind_blended;  // RTV1 dropped for a draw with RT0 blending enabled
  uint32_t blended_draws;  // main-pass draws with RT0 blending enabled (no MV write)
  uint32_t main_pass_draws;  // opaque main-pass draws
  uint32_t t2_pushes;
  uint32_t palette_lines;
  float max_palette_delta;
};

// One per distinct material VS seen. The hash is atomic so IsMaterialVs can scan it from any thread; counters are render-thread only.
struct VsRecord {
  std::atomic<uint32_t> hash;
  bool view_proj_used;
  bool is_velocity_vs;
  uint32_t draws;
  uint32_t draws_with_ps;
  uint32_t palette_hits;
  uint32_t palette_misses;
  uint32_t spawn_invalid;
};

// Per-frame event counters, filled only while diagnosing.
struct FrameTiming {
  uint32_t unmaps;
  uint32_t unmaps_vs_material;  // VS bound at unmap time is a material VS
  uint32_t consumed_draws;
  uint32_t consumed_same_vs;  // draw's VS equals the VS bound when its buffer was unmapped
  uint32_t maps_material_vs;  // maps with a material VS bound
  uint32_t pending_miss_at_unmap;  // unmaps with a material VS bound whose map was not recorded
  uint32_t node_lookups;
  uint32_t node_probes;
  uint32_t node_multi_cell;  // lookups that probed more than one cell
  uint32_t palette_vs_c271x;  // draws of the known constant-palette VS with c271.x != 0
  uint32_t node_fallbacks;  // index missed, the generation being filled was scanned
  uint32_t fallback_hits;
  uint32_t index_records;  // records in the node index built at this frame's swap
  uint32_t late_index_builds;
  uint64_t index_build;  // ticks the build took
  // Summed over the printed frames from FrameStats.
  uint32_t blend_queries;
  uint32_t rtv1_rebinds;
  uint32_t b0_writes;
};

struct CameraCandidate {
  std::array<float, 16> matrix;
  uint32_t votes;  // draws that carried this matrix (every draw votes while candidate_diag is set)
  // Distinct (RTV0, viewport) pairs of the voting draws, recorded only while candidate_diag is set.
  uint32_t target_count;
  std::array<uint64_t, MAX_CANDIDATE_TARGETS> rtv0;
  std::array<std::array<float, 2>, MAX_CANDIDATE_TARGETS> viewport;
};

// Set while a pair capture is armed: every material draw votes and is attributed, the candidate table has MAX_DIAG_CANDIDATES slots and the
// frame's candidates are logged to mvcap.
inline std::atomic<bool> candidate_diag = false;

struct CandidateSnapshot {
  uint32_t count;
  int32_t leader;
  std::array<CameraCandidate, MAX_DIAG_CANDIDATES> items;
};

// Everything below is touched only on the render thread (except where an atomic is used).
struct RenderState {
  uint64_t frame;
  uint64_t seen_signal;
  uint64_t seen_activation;
  std::array<CameraCandidate, MAX_DIAG_CANDIDATES> candidates;
  uint32_t candidate_count;
  int32_t leader;  // candidate with the most votes so far this frame, -1 if none
  uint64_t frame_vs_mask;  // bit per vs_records index that drew this frame
  uint32_t eligible_votes;
  uint32_t camera_unmaps;
  bool frame_diag;  // this frame is logged (FULL block, past warm-up)
  bool camera_settled;  // enough votes: c0..c3 are no longer read or compared this frame
  bool has_current_camera;
  bool has_previous_camera;
  bool camera_reset;  // the settled camera jumped from the previous frame's (CameraReset())
  float camera_delta = -1.f;  // position distance to the previous camera, -1 until measured
  float camera_angle = -1.f;  // forward direction change in degrees
  std::array<float, 16> current_camera;
  std::array<float, 16> previous_camera;
  uint64_t bound_t0;  // SRV last bound at VS t0
  uint64_t frame_t0;  // t0 of this frame's first skinned material draw
  uint64_t previous_t0;
  uint32_t frame_t0_variants;
  BufferEntry* bound_b0;
  DrawMotion motion;
  bool motion_valid;
  bool draw_has_ps;  // the current material draw has a pixel shader bound
  // Render targets as last bound by the game or by mv_targets.hpp (zero until the first bind event after capture starts).
  uint64_t bound_rtv0;
  uint64_t bound_rtv1;
  uint64_t bound_dsv;
  uint32_t bound_rtv_count;
  bool rebinding;
  uint64_t scene_rtv;  // RTV0 whose scene-target check is cached
  uint64_t scene_rtv_frame;
  bool scene_rtv_is_scene;
  uint64_t main_pass_frame;  // frame of the last main-pass draw (first-draw-per-frame work)
  uint64_t main_rtv0;  // RTV0 of the last scene-phase main-pass draw (the scene color the upscale reads)
  uint64_t main_rtv0_frame;
  bool vs_t2_dirty;  // the game rebound VS t2 since mv_targets.hpp pushed it
  FrameStats stats;
  FrameTiming timing;
  uint64_t bound_vs_pipeline;
  int32_t bound_vs_record;  // vs_records index of the bound VS, -1 if not material
  std::string lines;
};

inline std::array<PendingMap, PENDING_MAPS> pending_maps;
inline uint32_t pending_next = 0;
inline std::array<BufferEntry, CONSTANT_RING_SIZE> constant_ring;
inline uint32_t constant_ring_next = 0;
inline std::array<VsCacheEntry, VS_CACHE_SIZE> vs_cache;
inline std::array<VsRecord, MAX_VS_RECORDS> vs_records;
inline uint32_t vs_record_count = 0;
inline renodx::utils::data::ParallelFlatHashMap<uint64_t, PipelineMaterial, std::shared_mutex> material_pipelines;
inline std::atomic<uint32_t> pipeline_epoch = 1;
// Thread of the latest draw while capture is active; OnPresent re-latches the render thread when it differs for two presents in a row.
inline std::atomic<uint32_t> last_draw_thread = 0;
inline uint32_t node_setups_seen = 0;
inline std::atomic<uint32_t> material_draws_last_frame = 0;
inline RenderState render;
inline FrameTiming timing_sum;
inline uint32_t timing_frames = 0;
inline uint64_t tsc_start = 0;
inline int64_t qpc_start = 0;
inline double ticks_per_us = 0.0;
inline double qpc_ticks_per_us = 1.0;
inline std::FILE* capture_file = nullptr;
// Set by OnPresent on the last frame of the last FULL block of an armed run; mv_targets.hpp copies the MV RT to staging at the next frame's first main-pass draw.
inline std::atomic<bool> mv_evidence_requested = false;

inline bool OnRenderThread() {
  return GetCurrentThreadId() == render_thread_id.load(std::memory_order_relaxed);
}

// Draw-time events run on a different thread than present, so the render thread is the first one to deliver a draw or bind event.
inline bool LatchRenderThread() {
  const uint32_t thread = GetCurrentThreadId();
  uint32_t expected = 0;
  if (render_thread_id.compare_exchange_strong(expected, thread)) {
    LogOnce(OneShot::kRenderThread, "render thread id {} (first draw/bind event)", thread);
    return true;
  }
  return expected == thread;
}

inline uint64_t sum_frame_material_draws = 0;
inline uint32_t total_material_draws = 0;

// Frame lines and the counters behind them are only produced in FULL blocks of the ablation run.
inline bool Diagnosing() {
  return capture_file != nullptr && capture_mode.load(std::memory_order_relaxed) == CaptureMode::kFull && !ab_warmup.load(std::memory_order_relaxed);
}

// Resolves a pipeline to its vs_records slot through the render-thread cache (no lock on a hit). -1 for a non-material VS.
inline const VsCacheEntry& ResolveVs(uint64_t pipeline_handle) {
  VsCacheEntry& cached = vs_cache[(pipeline_handle >> 4) % VS_CACHE_SIZE];
  const uint32_t epoch = pipeline_epoch.load(std::memory_order_relaxed);
  if (cached.pipeline == pipeline_handle && cached.epoch == epoch) return cached;

  cached = {.pipeline = pipeline_handle, .epoch = epoch, .record = -1};
  bool view_proj_used = false;
  bool is_velocity_vs = false;
  const bool is_material = material_pipelines.if_contains(pipeline_handle, [&](const auto& pair) {
    view_proj_used = pair.second.view_proj_used;
    is_velocity_vs = pair.second.is_velocity_vs;
  });
  if (!is_material) return cached;

  const uint32_t vs_hash = renodx::utils::pipeline::GetPipelineShaderHash(reshade::api::pipeline{pipeline_handle}, reshade::api::pipeline_stage::vertex_shader);
  for (uint32_t i = 0; i < vs_record_count; i++) {
    if (vs_records[i].hash.load(std::memory_order_relaxed) == vs_hash) cached.record = static_cast<int32_t>(i);
  }
  if (cached.record < 0 && vs_record_count < MAX_VS_RECORDS) {
    VsRecord& added = vs_records[vs_record_count];
    added.view_proj_used = view_proj_used;
    added.is_velocity_vs = is_velocity_vs;
    added.hash.store(vs_hash, std::memory_order_relaxed);
    cached.record = static_cast<int32_t>(vs_record_count++);
    LogOnce(OneShot::kMaterialDraw, "first material VS resolved: vs={:#010x} uses_viewproj={} is_velocity_vs={}", vs_hash, view_proj_used, is_velocity_vs);
  } else if (cached.record < 0) {
    LogOnce(OneShot::kVsRecordsFull, "material VS record table full ({} entries)", MAX_VS_RECORDS);
  }
  return cached;
}

// The camera position solves the clip x, y and w rows = 0 (c0, c1, c3); row 3's xyz is the forward direction.
inline bool CameraPose(const std::array<float, 16>& matrix, std::array<float, 3>* position, std::array<float, 3>* forward) {
  const auto cross = [](const float* a, const float* b) { return std::array<float, 3>{a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]}; };
  const float* row_x = &matrix[0];
  const float* row_y = &matrix[4];
  const float* row_w = &matrix[12];
  const auto yw = cross(row_y, row_w);
  const auto wx = cross(row_w, row_x);
  const auto xy = cross(row_x, row_y);
  const float determinant = row_x[0] * yw[0] + row_x[1] * yw[1] + row_x[2] * yw[2];
  const float length = std::hypot(row_w[0], row_w[1], row_w[2]);
  if (!(std::fabs(determinant) > 1e-12f) || !(length > 0.f)) return false;
  for (uint32_t axis = 0; axis < 3; axis++) {
    (*position)[axis] = -(row_x[3] * yw[axis] + row_y[3] * wx[axis] + row_w[3] * xy[axis]) / determinant;
    (*forward)[axis] = row_w[axis] / length;
  }
  return true;
}

// Depth is z/w = A + B / d for a point at view distance d (w): rows 2 and 3 give A and B, and D3D depth 0..1 maps d = near..far.
inline void CameraDepthRange(const std::array<float, 16>& matrix, float* near_plane, float* far_plane) {
  const float* row_z = &matrix[8];
  const float* row_w = &matrix[12];
  const float length_squared = row_w[0] * row_w[0] + row_w[1] * row_w[1] + row_w[2] * row_w[2];
  const float a = (row_z[0] * row_w[0] + row_z[1] * row_w[1] + row_z[2] * row_w[2]) / length_squared;
  const float b = row_z[3] - a * row_w[3];
  *near_plane = -b / a;
  *far_plane = b / (1.f - a);
}

// Measures the current leader against the previous frame's camera and sets camera_reset, camera_delta and camera_angle. The settle
// cutoff only limits camera votes; this runs at frame swap and on demand (CameraReset()).
inline void UpdateCameraReset() {
  if (!render.has_current_camera || !render.has_previous_camera) return;
  std::array<float, 3> current_position;
  std::array<float, 3> current_forward;
  std::array<float, 3> previous_position;
  std::array<float, 3> previous_forward;
  if (!CameraPose(render.current_camera, &current_position, &current_forward) || !CameraPose(render.previous_camera, &previous_position, &previous_forward)) return;
  render.camera_delta = std::hypot(current_position[0] - previous_position[0], current_position[1] - previous_position[1], current_position[2] - previous_position[2]);
  const float cosine = current_forward[0] * previous_forward[0] + current_forward[1] * previous_forward[1] + current_forward[2] * previous_forward[2];
  render.camera_angle = std::acos(std::clamp(cosine, -1.f, 1.f)) * (180.f / 3.14159265f);
  render.camera_reset = render.camera_delta > CAMERA_RESET_DISTANCE || render.camera_angle > CAMERA_RESET_DEGREES;
  if (render.camera_reset) {
    LogOnce(OneShot::kCameraReset, "camera reset: moved {:.5g} units, turned {:.4g} degrees", render.camera_delta, render.camera_angle);
  }
}

// Copies this frame's candidate table (votes so far). Render thread only.
inline CandidateSnapshot SnapshotCandidates() {
  CandidateSnapshot snapshot = {};
  snapshot.count = render.candidate_count;
  snapshot.leader = render.leader;
  std::copy_n(render.candidates.begin(), render.candidate_count, snapshot.items.begin());
  return snapshot;
}

// One mvcap line per candidate (up to MAX_CANDIDATE_LOG_CANDIDATES by votes) for the frame that just ended; armed pair captures only.
inline void LogCandidates() {
  static uint32_t lines = 0;
  std::array<uint32_t, MAX_DIAG_CANDIDATES> order = {};
  for (uint32_t i = 0; i < render.candidate_count; i++) order[i] = i;
  std::sort(order.begin(), order.begin() + render.candidate_count, [](uint32_t a, uint32_t b) { return render.candidates[a].votes > render.candidates[b].votes; });
  for (uint32_t rank = 0; rank < std::min(render.candidate_count, MAX_CANDIDATE_LOG_CANDIDATES) && lines < MAX_CANDIDATE_LOG_LINES; rank++, lines++) {
    const CameraCandidate& candidate = render.candidates[order[rank]];
    std::array<float, 3> position = {};
    std::array<float, 3> forward = {};
    float near_plane = 0.f;
    float far_plane = 0.f;
    const bool posed = CameraPose(candidate.matrix, &position, &forward);
    CameraDepthRange(candidate.matrix, &near_plane, &far_plane);
    std::string matrix;
    for (const float value : candidate.matrix) matrix += std::format("{:.9g} ", value + 0.f);
    std::string targets;
    for (uint32_t i = 0; i < candidate.target_count; i++) targets += std::format(" rtv0={:#x} vp={}x{}", candidate.rtv0[i], candidate.viewport[i][0], candidate.viewport[i][1]);
    const std::string line = std::format("candidate frame={} {}/{} leader={} votes={} posed={} pos=[{:.5g} {:.5g} {:.5g}] fwd=[{:.5g} {:.5g} {:.5g}] near={:.5g} far={:.5g} matrix=[{}]{}",
                                         render.frame, rank + 1, render.candidate_count, order[rank] == static_cast<uint32_t>(render.leader), candidate.votes, posed, position[0], position[1],
                                         position[2], forward[0], forward[1], forward[2], near_plane, far_plane, matrix, targets);
    if (capture_file != nullptr) {
      std::fprintf(capture_file, "%s\n", line.c_str());
    } else {
      reshade::log::message(reshade::log::level::info, line.c_str());
    }
  }
}

// Records the draw's (RTV0, viewport) on its candidate the first time that pair is seen.
inline void NoteCandidateTarget(reshade::api::command_list* cmd_list, CameraCandidate* candidate) {
  if (candidate->target_count >= MAX_CANDIDATE_TARGETS) return;
  std::array<float, 2> viewport = {};
  if (cmd_list->get_device()->get_api() == reshade::api::device_api::d3d11) {
    UINT count = 1;
    D3D11_VIEWPORT native = {};
    reinterpret_cast<ID3D11DeviceContext*>(cmd_list->get_native())->RSGetViewports(&count, &native);
    viewport = {native.Width, native.Height};
  }
  for (uint32_t i = 0; i < candidate->target_count; i++) {
    if (candidate->rtv0[i] == render.bound_rtv0 && candidate->viewport[i] == viewport) return;
  }
  candidate->rtv0[candidate->target_count] = render.bound_rtv0;
  candidate->viewport[candidate->target_count++] = viewport;
}

// Runs on the render thread at its first event after a present (or after capture switched on). Swaps previous/current frame
// state (camera, matrix map, node table generation) and writes the diagnostic frame line for the frame that just ended.
inline void SyncFrame() {
  const uint64_t signal = frame_signal.load(std::memory_order_relaxed);
  if (signal == render.seen_signal) return;
  const uint64_t activation = activation_count.load(std::memory_order_relaxed);

  if (activation != render.seen_activation) {
    const uint64_t frame = render.frame;
    render = {};
    render.frame = frame + 1;
    render.seen_activation = activation;
    render.seen_signal = signal;
    render.leader = -1;
    render.bound_vs_record = -1;
    render.frame_diag = Diagnosing();
    late_index_valid = false;
    late_index_builds = 0;
    late_indexed_total = 0;
    pending_maps = {};
    constant_ring = {};
    pending_next = 0;
    constant_ring_next = 0;
    for (std::atomic<uint32_t>& epoch : node_epochs) epoch.fetch_add(1, std::memory_order_relaxed);
    return;
  }
  render.seen_signal = signal;

  const bool ring_advanced = render.frame_t0 != 0 && render.previous_t0 != 0 && render.frame_t0 != render.previous_t0;
  if (ring_advanced) {
    LogOnce(OneShot::kRingAdvance, "matrix map ring advanced: SRV {:#x} -> {:#x}", render.previous_t0, render.frame_t0);
  }
  uint32_t setups_total = 0;
  for (uint32_t worker = 0; worker < std::min(worker_count.load(std::memory_order_relaxed), MAX_WORKER_THREADS); worker++) {
    setups_total += worker_nodes[worker].setups.load(std::memory_order_relaxed);
  }
  const uint32_t node_setups = setups_total - node_setups_seen;
  node_setups_seen = setups_total;
  node_setups_last_frame.store(node_setups, std::memory_order_relaxed);
  material_draws_last_frame.store(render.stats.material_draws, std::memory_order_relaxed);

  UpdateCameraReset();
  if (render.frame_diag) {
    const FrameStats& stats = render.stats;
    uint32_t runner_up_votes = 0;
    for (uint32_t i = 0; i < render.candidate_count; i++) {
      if (static_cast<int32_t>(i) != render.leader) runner_up_votes = std::max(runner_up_votes, render.candidates[i].votes);
    }
    const uint32_t winner_votes = (render.leader >= 0 ? render.candidates[render.leader].votes : 0);
    sum_frame_material_draws += stats.material_draws;
    std::string camera = "none";
    if (render.has_current_camera) {
      camera = "[";
      for (const float value : render.current_camera) camera += std::format("{:.5g} ", value + 0.f);
      camera += "]";
    }
    const FrameTiming& timing = render.timing;
    timing_frames++;
    timing_sum.unmaps += timing.unmaps;
    timing_sum.unmaps_vs_material += timing.unmaps_vs_material;
    timing_sum.consumed_draws += timing.consumed_draws;
    timing_sum.consumed_same_vs += timing.consumed_same_vs;
    timing_sum.maps_material_vs += timing.maps_material_vs;
    timing_sum.pending_miss_at_unmap += timing.pending_miss_at_unmap;
    timing_sum.node_lookups += timing.node_lookups;
    timing_sum.node_probes += timing.node_probes;
    timing_sum.node_multi_cell += timing.node_multi_cell;
    timing_sum.palette_vs_c271x += timing.palette_vs_c271x;
    timing_sum.node_fallbacks += timing.node_fallbacks;
    timing_sum.fallback_hits += timing.fallback_hits;
    timing_sum.late_index_builds += timing.late_index_builds;
    timing_sum.index_records += timing.index_records;
    timing_sum.index_build += timing.index_build;
    timing_sum.blend_queries += stats.blend_queries;
    timing_sum.rtv1_rebinds += stats.rtv1_rebinds;
    timing_sum.b0_writes += stats.prev_writes;
    std::fprintf(capture_file,
                 "frame %llu: unmaps=%u "
                 "unmaps_vs_material=%u consumed=%u consumed_same_vs=%u maps_material_vs=%u pending_miss_at_unmap=%u node_probe_avg=%.2f node_multi_cell=%u palette_vs_c271x=%u node_fallbacks=%u fallback_hits=%u late_index_builds=%u index_records=%u node_index_build_us=%.1f node_setups=%u material_draws=%u no_ps=%u static=%u skinned=%u palette_hit=%u palette_miss=%u spawn_invalid=%u "
                 "unassociated=%u max_palette_delta=%.5g t0=%#llx prev_t0=%#llx ring_advanced=%d t0_variants=%u distinct_vs=%d camera_votes=%u/%u candidates=%u prev_writes=%u delta_nonidentity=%u skipped_uses_prev=%u rtv1_rebinds=%u blend_queries=%u b0_writes=%u rtv1_verified=%u rtv1_unbind_blended=%u blended_draws=%u t2_pushes=%u camera_reset=%d camera_delta=%.5g camera_angle=%.4g camera=%s\n%s",
                 static_cast<unsigned long long>(render.frame), timing.unmaps, timing.unmaps_vs_material, timing.consumed_draws, timing.consumed_same_vs, timing.maps_material_vs,
                 timing.pending_miss_at_unmap, (timing.node_lookups != 0 ? static_cast<double>(timing.node_probes) / timing.node_lookups : 0.0), timing.node_multi_cell, timing.palette_vs_c271x, timing.node_fallbacks, timing.fallback_hits, timing.late_index_builds, timing.index_records,
                 static_cast<double>(timing.index_build) / ticks_per_us,
                 node_setups,
                 stats.material_draws, stats.no_ps_draws, stats.static_draws, stats.skinned_draws,
                 stats.palette_hits, stats.palette_misses, stats.spawn_invalid, stats.unassociated_draws, stats.max_palette_delta,
                 static_cast<unsigned long long>(render.frame_t0), static_cast<unsigned long long>(render.previous_t0), static_cast<int>(ring_advanced),
                 render.frame_t0_variants, std::popcount(render.frame_vs_mask), winner_votes, runner_up_votes, render.candidate_count,
                 stats.prev_writes, stats.delta_nonidentity, stats.skipped_uses_prev, stats.rtv1_rebinds, stats.blend_queries, stats.prev_writes, stats.rtv1_verified, stats.rtv1_unbind_blended, stats.blended_draws, stats.t2_pushes, static_cast<int>(render.camera_reset), render.camera_delta, render.camera_angle,
                 camera.c_str(), render.lines.c_str());
    std::fflush(capture_file);
  }

  render.previous_camera = render.current_camera;
  render.has_previous_camera = render.has_current_camera;
  render.has_current_camera = false;
  render.camera_reset = false;
  render.camera_delta = -1.f;
  render.camera_angle = -1.f;
  if (candidate_diag.load(std::memory_order_relaxed)) LogCandidates();
  render.candidate_count = 0;
  render.leader = -1;
  render.frame_vs_mask = 0;
  render.eligible_votes = 0;
  render.camera_settled = false;
  render.previous_t0 = render.frame_t0;
  render.frame_t0 = 0;
  render.frame_t0_variants = 0;
  render.stats = {};
  render.timing = {};
  render.lines.clear();
  render.frame++;

  const uint32_t next_generation = 1 - node_generation.load(std::memory_order_relaxed);
  node_epochs[next_generation].fetch_add(1, std::memory_order_relaxed);
  node_generation.store(next_generation, std::memory_order_relaxed);
  // The generation workers just finished is now the "previous" one that this frame's draws look up.
  const uint64_t build_start = (Diagnosing() ? __rdtsc() : 0);
  const uint32_t indexed_records = BuildNodeIndex(1 - next_generation, &node_index);
  late_index_valid = false;
  late_index_builds = 0;
  late_indexed_total = 0;
  render.frame_diag = Diagnosing();
  if (build_start != 0) {
    render.timing.index_build = __rdtsc() - build_start;
    render.timing.index_records = indexed_records;
  }
}

inline void HandleDraw(reshade::api::command_list* cmd_list) {
  render.motion_valid = false;
  if (!capture_active.load(std::memory_order_relaxed) || cmd_list == nullptr) return;
  last_draw_thread.store(GetCurrentThreadId(), std::memory_order_relaxed);
  if (!LatchRenderThread()) return;
  SyncFrame();

  const auto vs_pipeline = renodx::utils::state::GetBoundShaderPipeline(cmd_list, reshade::api::pipeline_stage::vertex_shader);
  if (vs_pipeline.handle == 0) return;
  const VsCacheEntry& cached = ResolveVs(vs_pipeline.handle);
  if (cached.record < 0) return;

  const BufferEntry* entry = render.bound_b0;
  if (entry == nullptr) {
    render.stats.unassociated_draws++;
    return;
  }
  if (Diagnosing()) {
    render.timing.consumed_draws++;
    if (entry->unmap_vs_pipeline == vs_pipeline.handle) render.timing.consumed_same_vs++;
  }
  VsRecord& vs = vs_records[cached.record];
  const bool has_ps = renodx::utils::state::GetBoundShaderPipeline(cmd_list, reshade::api::pipeline_stage::pixel_shader).handle != 0;
  if (entry->palette_set && entry->map_factor[0] != 0.f && Diagnosing()) {
    constexpr std::array<uint32_t, 7> PALETTE_VS = {0x352689E4, 0x3C72D815, 0xD7D4A961, 0x18F42485, 0x0C423EBD, 0x7E2FAC94, 0xF69EEF57};
    const uint32_t hash = vs.hash.load(std::memory_order_relaxed);
    render.timing.palette_vs_c271x += std::find(PALETTE_VS.begin(), PALETTE_VS.end(), hash) != PALETTE_VS.end();
  }

  // Classified at unmap (OnUnmapBufferRegion), where the previous-frame constants are written.
  render.motion = entry->motion;
  const DrawMotion& motion = render.motion;
  const NodeRecord* node = entry->node;
  const bool palette_set = entry->palette_set;
  render.motion_valid = true;
  render.draw_has_ps = has_ps;
  render.stats.material_draws++;

  render.frame_vs_mask |= (1ull << cached.record);

  // Depth-only draws (no PS) and VS that never read gXfViewProj must not vote for the camera or supply the matrix map.
  if (has_ps) {
    const bool diag_candidates = candidate_diag.load(std::memory_order_relaxed);
    if (vs.view_proj_used && entry->has_camera && (diag_candidates || !render.camera_settled)) {
      // Vote: the camera is the matrix most material draws with a PS carry in c0..c3 (the first draws can be fixed-camera overlays).
      CameraCandidate* match = nullptr;
      for (uint32_t i = 0; i < render.candidate_count; i++) {
        if (std::memcmp(render.candidates[i].matrix.data(), entry->camera, sizeof(entry->camera)) == 0) match = &render.candidates[i];
      }
      if (match == nullptr) {
        // When full, evict the weakest non-leader: cube-map probe faces (once per second) would otherwise lock out the scene camera.
        uint32_t slot = render.candidate_count;
        const uint32_t capacity = (diag_candidates ? MAX_DIAG_CANDIDATES : MAX_CAMERA_CANDIDATES);
        if (slot == capacity) {
          slot = (render.leader == 0 ? 1 : 0);
          for (uint32_t i = 0; i < capacity; i++) {
            if (static_cast<int32_t>(i) != render.leader && render.candidates[i].votes < render.candidates[slot].votes) slot = i;
          }
        } else {
          render.candidate_count++;
        }
        match = &render.candidates[slot];
        std::memcpy(match->matrix.data(), entry->camera, sizeof(entry->camera));
        match->votes = 0;
        match->target_count = 0;
      }
      if (match != nullptr) {
        match->votes++;
        if (diag_candidates) NoteCandidateTarget(cmd_list, match);
        const auto index = static_cast<int32_t>(match - render.candidates.data());
        if (render.leader < 0 || (index != render.leader && match->votes > render.candidates[render.leader].votes)) {
          render.leader = index;
          render.current_camera = match->matrix;
          render.has_current_camera = true;
          LogOnce(OneShot::kCamera, "camera leader changed: vs={:#010x} c0 row0=[{:.5g} {:.5g} {:.5g} {:.5g}]", vs.hash.load(std::memory_order_relaxed),
                  entry->camera[0], entry->camera[1], entry->camera[2], entry->camera[3]);
        }
      }
      // Settled: a leader with >= 64 votes and at least 4x the runner-up.
      render.eligible_votes++;
      uint32_t runner_up_votes = 0;
      for (uint32_t i = 0; i < render.candidate_count; i++) {
        if (static_cast<int32_t>(i) != render.leader) runner_up_votes = std::max(runner_up_votes, render.candidates[i].votes);
      }
      const uint32_t leader_votes = (render.leader >= 0 ? render.candidates[render.leader].votes : 0);
      // No total-vote cap: cube-map probe faces come first and a cap ended the vote with a probe face leading (83/45 on probe frames).
      render.camera_settled = !diag_candidates && leader_votes >= CAMERA_LEADER_MIN_VOTES && leader_votes >= 4 * runner_up_votes;
    }
    // c271 set means the draw samples the matrix map; static draws can leave a stale t0 bound.
    if (entry->map_factor_set && render.bound_t0 != 0) {
      if (render.frame_t0 == 0) {
        render.frame_t0 = render.bound_t0;
        LogOnce(OneShot::kT0Captured, "first VS t0 SRV captured: {:#x} (vs={:#010x})", render.frame_t0, vs.hash.load(std::memory_order_relaxed));
      } else if (render.frame_t0 != render.bound_t0) {
        render.frame_t0_variants++;
      }
    }
  }

  if (!Diagnosing()) return;
  FrameStats& stats = render.stats;
  vs.draws++;
  if (has_ps) {
    vs.draws_with_ps++;
  } else {
    stats.no_ps_draws++;
  }
  switch (motion.cls) {
    case DrawClass::kStatic:
      stats.static_draws++;
      break;
    case DrawClass::kTextureSkinned:
      stats.skinned_draws++;
      break;
    case DrawClass::kConstantPalette:
      stats.palette_hits++;
      vs.palette_hits++;
      if (!motion.prev_valid) {
        stats.spawn_invalid++;
        vs.spawn_invalid++;
      }
      break;
    case DrawClass::kNone:
      break;
  }
  if (palette_set && node == nullptr) {
    stats.palette_misses++;
    vs.palette_misses++;
  }
  if (node != nullptr) {
    const float delta = std::hypot(entry->joint0[3] - node->prev_world[3], entry->joint0[7] - node->prev_world[7], entry->joint0[11] - node->prev_world[11]);
    stats.max_palette_delta = std::max(stats.max_palette_delta, delta);
    if (palette_lines_enabled.load(std::memory_order_relaxed) && delta > PALETTE_LINE_MIN_DELTA && stats.palette_lines < MAX_PALETTE_LINES_PER_FRAME) {
      stats.palette_lines++;
      render.lines += std::format("  palette vs={:#010x} delta={:.5g} prev_valid={} has_ps={} t=[{:.5g} {:.5g} {:.5g}] prev_t=[{:.5g} {:.5g} {:.5g}]\n", vs.hash.load(std::memory_order_relaxed), delta,
                                  motion.prev_valid, has_ps, entry->joint0[3], entry->joint0[7], entry->joint0[11], node->prev_world[3], node->prev_world[7],
                                  node->prev_world[11]);
    }
  }
}

}  // namespace internal

// Valid inside the draw event for material draws, nullptr otherwise. The draw handlers in mv_targets.hpp run capture's HandleDraw
// first; consumers call this from the same handler chain after them.
inline const DrawMotion* MotionForDraw(reshade::api::command_list*) {
  return (internal::render.motion_valid && internal::OnRenderThread() ? &internal::render.motion : nullptr);
}

// VS t0 SRV that skinned material draws bound in the previous frame (matrix map ring); null handle if none.
inline reshade::api::resource_view PrevMatrixMapView() {
  return reshade::api::resource_view{internal::render.previous_t0};
}

// 16 floats (row-major as stored in c0..c3); nullptr until two consecutive frames have supplied a camera.
inline const float* PrevViewProj() {
  const bool ready = internal::render.has_previous_camera && internal::render.has_current_camera;
  return (ready ? internal::render.previous_camera.data() : nullptr);
}

inline const float* CurViewProj() {
  const bool ready = internal::render.has_previous_camera && internal::render.has_current_camera;
  return (ready ? internal::render.current_camera.data() : nullptr);
}

// True when the frame's settled camera jumped from the previous frame's (more than 200 units or 30 degrees), measured on demand from the current leader.
inline bool CameraReset() {
  internal::UpdateCameraReset();
  return internal::render.camera_reset;
}

inline bool IsMaterialVs(uint32_t hash) {
  const auto records = std::span(internal::vs_records.data(), std::min(internal::vs_record_count, internal::MAX_VS_RECORDS));
  return std::any_of(records.begin(), records.end(), [hash](const internal::VsRecord& record) { return record.hash.load(std::memory_order_relaxed) == hash; });
}

inline uint32_t MaterialDrawsLastFrame() {
  return internal::material_draws_last_frame.load(std::memory_order_relaxed);
}

// Called when a multisampled scene target is created. The captured previous-frame data would be resolved wrongly, so the
// feature disables itself for the rest of the session.
inline void NotifyMultisampledScene(uint32_t samples) {
  internal::msaa_disabled.store(true);
  internal::UpdateCaptureActive();
  internal::LogOnce(internal::OneShot::kMsaa, "MSAA scene target ({} samples) detected: motion vector capture disabled until restart", samples);
}

// The scene targets are single-sampled again (the mod forced the engine's MSAA count to 1 and they were rebuilt): capture may resume.
inline void ClearMultisampledScene() {
  if (!internal::msaa_disabled.exchange(false)) return;
  internal::UpdateCaptureActive();
  reshade::log::message(reshade::log::level::info, "deadrising: mv single-sample scene target created after MSAA was forced off: motion vector capture re-enabled");
}

// Only draw buffers mapped while a material VS is bound are recorded; the VS is bound before the engine maps the buffer for its draw.
inline void OnMapBufferRegion(reshade::api::device*, reshade::api::resource resource, uint64_t, uint64_t, reshade::api::map_access, void** data) {
  if (!internal::capture_active.load(std::memory_order_relaxed) || resource.handle == 0 || data == nullptr || *data == nullptr) return;
  if (!internal::OnRenderThread()) return;
  internal::SyncFrame();
  if (internal::render.bound_vs_record < 0) return;
  internal::render.timing.maps_material_vs++;
  // This game is D3D11-only, so the ReShade resource handle is the native ID3D11Buffer (cheaper than get_resource_desc).
  D3D11_BUFFER_DESC desc;
  reinterpret_cast<ID3D11Buffer*>(resource.handle)->GetDesc(&desc);
  if (desc.ByteWidth != internal::DRAW_BUFFER_SIZE) return;

  internal::pending_maps[internal::pending_next++ % internal::PENDING_MAPS] = {.handle = resource.handle, .mapped = *data};
  internal::LogOnce(internal::OneShot::kMapPointer, "map pointer recorded for a {}-byte buffer with a material VS bound: {}", internal::DRAW_BUFFER_SIZE, *data);
}

inline void OnUnmapBufferRegion(reshade::api::device*, reshade::api::resource resource) {
  if (!internal::capture_active.load(std::memory_order_relaxed) || resource.handle == 0 || !internal::OnRenderThread()) return;
  internal::SyncFrame();
  const bool diagnosing = internal::Diagnosing();
  if (diagnosing) internal::render.timing.unmaps++;
  if (internal::render.bound_vs_record < 0) return;
  if (diagnosing) internal::render.timing.unmaps_vs_material++;

  internal::PendingMap* pending = nullptr;
  for (internal::PendingMap& candidate : internal::pending_maps) {
    if (candidate.handle == resource.handle) pending = &candidate;
  }
  if (pending == nullptr) {
    internal::render.timing.pending_miss_at_unmap++;
    return;
  }
  internal::BufferEntry& entry = internal::constant_ring[internal::constant_ring_next++ % internal::CONSTANT_RING_SIZE];
  entry.handle = resource.handle;
  entry.unmap_vs_pipeline = internal::render.bound_vs_pipeline;
  auto* bytes = static_cast<uint8_t*>(pending->mapped);
  std::memcpy(entry.joint0, bytes + internal::JOINT0_OFFSET, sizeof(entry.joint0));
  std::memcpy(entry.map_factor, bytes + internal::MAP_FACTOR_OFFSET, sizeof(entry.map_factor));
  const internal::VsRecord& vs = internal::vs_records[internal::render.bound_vs_record];
  // Every 8th buffer whose VS reads gXfViewProj is sampled for the camera vote.
  entry.has_camera = false;
  const bool diag_candidates = internal::candidate_diag.load(std::memory_order_relaxed);
  if ((diag_candidates || !internal::render.camera_settled) && vs.view_proj_used && ((internal::render.camera_unmaps++ & 7) == 0 || diag_candidates)) {
    std::memcpy(entry.camera, bytes + internal::CAMERA_OFFSET, sizeof(entry.camera));
    entry.has_camera = true;
  }

  entry.map_factor_set = internal::AnyNonZero(entry.map_factor, 4);
  entry.palette_set = internal::AnyNonZero(entry.joint0, 12) && !internal::Close12(entry.joint0, internal::IDENTITY_3X4.data());
  internal::NodeLookup lookup = {};
  // No c271 gate: constant-palette VS also draw with c271.x != 0 (168/192/216 in mvthrow) and still match nodes.
  entry.node = (entry.palette_set ? internal::FindNode(entry.joint0, &lookup) : nullptr);
  if (entry.palette_set && diagnosing) {
    internal::FrameTiming& timing = internal::render.timing;
    timing.node_lookups++;
    timing.node_probes += lookup.probes;
    timing.node_multi_cell += lookup.multi_cell;
    timing.node_fallbacks += lookup.used_fallback;
    timing.fallback_hits += lookup.fallback_hit;
    timing.late_index_builds = internal::late_index_builds;
  }
  entry.motion = {};
  if (entry.node != nullptr) {
    entry.motion.cls = DrawClass::kConstantPalette;
    std::memcpy(entry.motion.prev_joint0, entry.node->prev_world, sizeof(entry.motion.prev_joint0));
    entry.motion.prev_valid = entry.node->prev_valid;
  } else if (entry.map_factor_set) {
    entry.motion.cls = DrawClass::kTextureSkinned;
    entry.motion.prev_valid = internal::render.previous_t0 != 0;
  } else {
    entry.motion.cls = DrawClass::kStatic;
    entry.motion.prev_valid = true;
  }

  if (vs.is_velocity_vs) {
    internal::render.stats.skipped_uses_prev++;
    internal::LogOnce(internal::OneShot::kSkippedUsesPrev, "VS {:#010x} skipped by rule gXfVelocityFactor used (RDEF c287): its b0 is not written", vs.hash.load(std::memory_order_relaxed));
  } else if (internal::capture_mode.load(std::memory_order_relaxed) != internal::CaptureMode::kCaptureOnly) {
    // CAPTURE-ONLY classifies the draw but leaves the previous-frame constants unwritten.
    // gXfPrevWorld (c32..c34), gXfPrevViewProj (c43..c46) and gXfTestParam (c49), unwritten in the main pass. The shader sees the class as 0 static, 1 skinned, 2 constant palette.
    // gXfPrevWorld holds the delta D with prev_pos = D * cur_world_pos: prevJoint0 * inverse(curJoint0) for a constant palette with a previous pose, identity otherwise.
    std::array<float, 12> delta = internal::IDENTITY_3X4;
    if (entry.motion.cls == DrawClass::kConstantPalette && entry.motion.prev_valid) internal::ComposeDelta(entry.motion.prev_joint0, entry.joint0, delta.data());
    std::memcpy(bytes + internal::PREV_WORLD_BYTE_OFFSET, delta.data(), sizeof(delta));
    if (!internal::Close12(delta.data(), internal::IDENTITY_3X4.data())) {
      internal::render.stats.delta_nonidentity++;
      float deviation = 0.f;
      for (size_t i = 0; i < delta.size(); i++) deviation = std::max(deviation, std::fabs(delta[i] - internal::IDENTITY_3X4[i]));
      if (deviation > internal::delta_max_deviation.load(std::memory_order_relaxed)) internal::delta_max_deviation.store(deviation, std::memory_order_relaxed);
    }
    const bool has_prev_camera = internal::render.has_previous_camera;
    if (has_prev_camera) {
      std::memcpy(bytes + internal::PREV_VIEW_PROJ_BYTE_OFFSET, internal::render.previous_camera.data(), 16 * sizeof(float));
    }
    const std::array<float, 4> test_param = {static_cast<float>(static_cast<int>(entry.motion.cls) - 1), (entry.motion.prev_valid ? 1.f : 0.f), (has_prev_camera ? 1.f : 0.f), 0.f};
    std::memcpy(bytes + internal::TEST_PARAM_BYTE_OFFSET, test_param.data(), sizeof(test_param));
    internal::render.stats.prev_writes++;
    internal::LogOnce(internal::OneShot::kFirstB0Write, "first b0 previous-frame write: vs={:#010x} class={} prev_valid={} prev_camera={}", vs.hash.load(std::memory_order_relaxed),
                      test_param[0], entry.motion.prev_valid, has_prev_camera);
  }
  *pending = {};
}

// Tracks the vertex pipeline on the render thread: map and unmap only record buffers while a material VS is bound.
inline void OnBindPipeline(reshade::api::command_list*, reshade::api::pipeline_stage stages, reshade::api::pipeline pipeline) {
  if (!internal::capture_active.load(std::memory_order_relaxed)) return;
  if ((stages & reshade::api::pipeline_stage::vertex_shader) == reshade::api::pipeline_stage{} || !internal::LatchRenderThread()) return;
  internal::SyncFrame();
  internal::render.bound_vs_pipeline = pipeline.handle;
  internal::render.bound_vs_record = (pipeline.handle != 0 ? internal::ResolveVs(pipeline.handle).record : -1);
}

// VS b0 and t0 binds: remember which buffer entry and which matrix map the next draw uses.
inline void OnPushDescriptors(reshade::api::command_list*, reshade::api::shader_stage stages, reshade::api::pipeline_layout, uint32_t,
                              const reshade::api::descriptor_table_update& update) {
  if (!internal::capture_active.load(std::memory_order_relaxed)) return;
  if ((stages & reshade::api::shader_stage::vertex) == reshade::api::shader_stage{}) return;
  if (update.count == 0 || update.descriptors == nullptr || !internal::LatchRenderThread()) return;
  internal::SyncFrame();
  // A bind covering VS t2 replaces the previous matrix map mv_targets.hpp pushed there.
  if (update.type == reshade::api::descriptor_type::shader_resource_view && update.binding <= 2 && 2 < update.binding + update.count) {
    internal::render.vs_t2_dirty = true;
  }
  if (update.binding != 0) return;
  switch (update.type) {
    case reshade::api::descriptor_type::constant_buffer: {
      const uint64_t buffer = static_cast<const reshade::api::buffer_range*>(update.descriptors)[0].buffer.handle;
      internal::render.bound_b0 = nullptr;
      for (uint32_t age = 1; age <= internal::CONSTANT_RING_SIZE && buffer != 0; age++) {
        internal::BufferEntry& candidate = internal::constant_ring[(internal::constant_ring_next - age) % internal::CONSTANT_RING_SIZE];
        if (candidate.handle == buffer) {
          internal::render.bound_b0 = &candidate;
          break;
        }
      }
      internal::LogOnce(internal::OneShot::kVsB0Bind, "VS b0 bind seen: buffer {:#x}", buffer);
      break;
    }
    case reshade::api::descriptor_type::shader_resource_view:
      internal::render.bound_t0 = static_cast<const reshade::api::resource_view*>(update.descriptors)[0].handle;
      break;
    default:
      break;
  }
}

// Parses the DXBC reflection (RDEF) of each created vertex shader: material when b0 holds gXfViewProj at byte 0, gXfJointWorld at 816
// and gXfMatrixMapFactor at 4336. Bounds-checked; anything unexpected means "not material".
inline void OnInitPipeline(reshade::api::device*, reshade::api::pipeline_layout, uint32_t subobject_count, const reshade::api::pipeline_subobject* subobjects,
                           reshade::api::pipeline pipeline) {
  if (pipeline.handle == 0 || subobjects == nullptr) return;
  for (uint32_t s = 0; s < subobject_count; s++) {
    if (subobjects[s].type != reshade::api::pipeline_subobject_type::vertex_shader || subobjects[s].count == 0 || subobjects[s].data == nullptr) continue;
    const auto& shader = static_cast<const reshade::api::shader_desc*>(subobjects[s].data)[0];
    const auto* base = static_cast<const uint8_t*>(shader.code);
    const size_t size = shader.code_size;
    if (base == nullptr || size < 36) return;

    const auto read_u32 = [base, size](size_t offset, uint32_t* out) {
      if (offset > size || size - offset < 4) return false;
      std::memcpy(out, base + offset, 4);
      return true;
    };
    const auto string_at = [base, size](size_t offset) {
      if (offset >= size) return std::string_view();
      const auto* text = reinterpret_cast<const char*>(base + offset);
      return std::string_view(text, strnlen(text, size - offset));
    };

    uint32_t magic = 0;
    uint32_t chunk_count = 0;
    if (!read_u32(0, &magic) || magic != 0x43425844u || !read_u32(28, &chunk_count) || chunk_count > 64) return;
    size_t rdef = 0;  // start of the RDEF chunk data; offsets inside it are relative to this
    size_t rdef_end = 0;
    for (uint32_t i = 0; i < chunk_count && rdef == 0; i++) {
      uint32_t chunk_offset = 0;
      uint32_t fourcc = 0;
      uint32_t chunk_size = 0;
      if (!read_u32(32 + i * 4, &chunk_offset) || !read_u32(chunk_offset, &fourcc) || !read_u32(chunk_offset + 4, &chunk_size)) return;
      if (fourcc == 0x46454452u && chunk_offset + 8ull + chunk_size <= size) {
        rdef = chunk_offset + 8;
        rdef_end = rdef + chunk_size;
      }
    }
    if (rdef == 0) return;

    uint32_t buffer_count = 0;
    uint32_t buffer_offset = 0;
    uint32_t resource_count = 0;
    uint32_t resource_offset = 0;
    uint32_t rd11 = 0;
    if (!read_u32(rdef, &buffer_count) || !read_u32(rdef + 4, &buffer_offset) || !read_u32(rdef + 8, &resource_count) ||
        !read_u32(rdef + 12, &resource_offset) || buffer_count > 64 || resource_count > 256) {
      return;
    }
    const size_t variable_size = (read_u32(rdef + 28, &rd11) && rd11 == 0x31314452u ? 40 : 24);  // SM5 adds texture/sampler fields

    // Name of the cbuffer bound at b0.
    std::string_view b0_name;
    for (uint32_t i = 0; i < resource_count; i++) {
      uint32_t name_offset = 0;
      uint32_t type = 0;
      uint32_t bind_point = 0;
      const size_t entry = rdef + resource_offset + i * 32ull;
      if (!read_u32(entry, &name_offset) || !read_u32(entry + 4, &type) || !read_u32(entry + 20, &bind_point)) return;
      if (type == 0 && bind_point == 0) b0_name = string_at(rdef + name_offset);
    }
    if (b0_name.empty() || rdef_end > size) return;

    for (uint32_t i = 0; i < buffer_count; i++) {
      uint32_t name_offset = 0;
      uint32_t variable_count = 0;
      uint32_t variable_offset = 0;
      const size_t buffer = rdef + buffer_offset + i * 24ull;
      if (!read_u32(buffer, &name_offset) || !read_u32(buffer + 4, &variable_count) || !read_u32(buffer + 8, &variable_offset) || variable_count > 512) return;
      if (string_at(rdef + name_offset) != b0_name) continue;

      bool has_view_proj = false;
      bool has_joint_world = false;
      bool has_map_factor = false;
      bool view_proj_used = false;
      bool is_velocity_vs = false;
      for (uint32_t v = 0; v < variable_count; v++) {
        uint32_t variable_name = 0;
        uint32_t start = 0;
        uint32_t flags = 0;
        const size_t variable = rdef + variable_offset + v * variable_size;
        if (!read_u32(variable, &variable_name) || !read_u32(variable + 4, &start) || !read_u32(variable + 12, &flags)) return;
        const std::string_view name = string_at(rdef + variable_name);
        if (name == "gXfViewProj" && start == internal::VIEW_PROJ_BYTE_OFFSET) {
          has_view_proj = true;
          view_proj_used = (flags & internal::SVF_USED) != 0;
        } else if (name == "gXfJointWorld" && start == internal::JOINT_WORLD_BYTE_OFFSET) {
          has_joint_world = true;
        } else if (name == "gXfMatrixMapFactor" && start == internal::MAP_FACTOR_BYTE_OFFSET) {
          has_map_factor = true;
        } else if (name == "gXfVelocityFactor" && start == internal::VELOCITY_FACTOR_BYTE_OFFSET) {
          is_velocity_vs |= (flags & internal::SVF_USED) != 0;
        }
      }
      if (has_view_proj && has_joint_world && has_map_factor) {
        internal::material_pipelines.insert_or_assign(pipeline.handle, internal::PipelineMaterial{.view_proj_used = view_proj_used, .is_velocity_vs = is_velocity_vs});
        internal::LogOnce(internal::OneShot::kMaterialPipeline, "first material VS pipeline {:#x}: gXfViewProj used={}", pipeline.handle, view_proj_used);
      }
      return;
    }
    return;
  }
}

// A destroyed matrix map SRV must not be pushed again.
inline void OnDestroyResourceView(reshade::api::device*, reshade::api::resource_view view) {
  for (uint64_t* tracked : {&internal::render.bound_t0, &internal::render.frame_t0, &internal::render.previous_t0}) {
    if (*tracked == view.handle) *tracked = 0;
  }
}

// Pipeline handles can be reused after destruction, which would leave a stale VS hash in the draw-time cache.
inline void OnDestroyPipeline(reshade::api::device*, reshade::api::pipeline pipeline) {
  internal::pipeline_epoch.fetch_add(1, std::memory_order_relaxed);
  internal::material_pipelines.erase(pipeline.handle);
}

// Ablation measurement while the log is armed: AB_BLOCK_PRESENTS-present blocks cycle through the CaptureMode values (FULL first, OFF last). Everything here runs on the present
// thread; the render thread is idle during OFF blocks, so the final per-VS table is read only after a closing OFF block.
namespace internal {

struct AbBucket {
  double render_us;
  double worker_us;
  double interval_us;
  uint32_t frames;
};

struct AbState {
  bool running;
  uint32_t interval;  // index of the interval that starts at the last present
  bool has_sample;
  int64_t last_qpc;
  uint64_t last_render_cycles;
  uint64_t last_worker_cycles;
  HANDLE render_handle;
  std::array<HANDLE, MAX_WORKER_THREADS> worker_handles;
  AbBucket block;
  std::array<AbBucket, ABLATION_MODES> totals;  // indexed by CaptureMode
};
inline AbState ab;

inline uint64_t ThreadCycles(HANDLE thread) {
  ULONG64 cycles = 0;
  return (thread != nullptr && QueryThreadCycleTime(thread, &cycles) ? cycles : 0);
}

constexpr std::array<const char*, ABLATION_MODES> MODE_NAMES = {"FULL", "FULL-NODIAG", "NO-FILL", "NO-RTV1", "CAPTURE-ONLY", "OFF"};

inline CaptureMode AbModeForInterval(uint32_t interval) {
  return static_cast<CaptureMode>((interval / AB_BLOCK_PRESENTS) % ABLATION_MODES);
}

inline void WriteAbBucket(const char* label, const AbBucket& bucket) {
  const double frames = std::max<double>(bucket.frames, 1.0);
  std::fprintf(capture_file, "%s frames=%u render_thread_us=%.1f worker_us=%.1f present_interval_us=%.1f\n", label, bucket.frames, bucket.render_us / frames,
               bucket.worker_us / frames, bucket.interval_us / frames);
}

}  // namespace internal

// Call once per present. Frame state is swapped on the render thread by SyncFrame; this only runs the A/B schedule (atomics and the log file).
inline void OnPresent() {
  using namespace internal;
  InstallHooks();
  if (capture_active.load(std::memory_order_relaxed)) {
    // The first draw/bind event can come from a boot or loading thread; follow the thread that draws now.
    static uint32_t mismatched_presents = 0;
    static uint32_t relatch_lines = 0;
    const uint32_t drawing = last_draw_thread.load(std::memory_order_relaxed);
    const uint32_t latched = render_thread_id.load(std::memory_order_relaxed);
    mismatched_presents = (drawing != 0 && latched != 0 && drawing != latched ? mismatched_presents + 1 : 0);
    if (mismatched_presents >= 2) {
      mismatched_presents = 0;
      render_thread_id.store(drawing, std::memory_order_relaxed);
      activation_count.fetch_add(1, std::memory_order_relaxed);
      if (relatch_lines++ < 8) {
        reshade::log::message(reshade::log::level::info, std::format("deadrising: mv render thread re-latched {} -> {} (draws come from another thread); frame state reset", latched, drawing).c_str());
      }
    }
  }
  LARGE_INTEGER qpc;
  QueryPerformanceCounter(&qpc);
  if (tsc_start == 0) {
    qpc_start = qpc.QuadPart;
    tsc_start = __rdtsc();
  }

  if (arm_requested.exchange(false) && !ab.running) {
    std::error_code error;
    std::filesystem::create_directories(std::filesystem::path(CAPTURE_LOG_PATH).parent_path(), error);
    if (fopen_s(&capture_file, CAPTURE_LOG_PATH, "w") != 0 || capture_file == nullptr) {
      capture_file = nullptr;
      reshade::log::message(reshade::log::level::warning, std::format("deadrising: mv cannot open {}", CAPTURE_LOG_PATH).c_str());
    } else {
      for (VsRecord& record : vs_records) {
        record.draws = record.draws_with_ps = record.palette_hits = record.palette_misses = record.spawn_invalid = 0;
      }
      timing_sum = {};
      timing_frames = 0;
      delta_max_deviation.store(0.f, std::memory_order_relaxed);
      sum_frame_material_draws = 0;
      LARGE_INTEGER qpc_frequency;
      QueryPerformanceFrequency(&qpc_frequency);
      qpc_ticks_per_us = static_cast<double>(qpc_frequency.QuadPart) / 1e6;
      const double elapsed_us = static_cast<double>(qpc.QuadPart - qpc_start) / qpc_ticks_per_us;
      ticks_per_us = (elapsed_us > 1000.0 ? static_cast<double>(__rdtsc() - tsc_start) / elapsed_us : 1.0);
      ab = {};
      gpu_timing.next_mode.store(static_cast<uint32_t>(CaptureMode::kFull));
      gpu_timing.next_counted.store(false);
      gpu_timing.reset_requested.store(true);
      gpu_timing.armed.store(true);
      ab.running = true;
      armed_presents.store(ARMED_PRESENTS);
      ab_off.store(false);
      capture_mode.store(CaptureMode::kFull);
      UpdateCaptureActive();
      reshade::log::message(reshade::log::level::info,
                            std::format("deadrising: mv logger armed for {} presents ({} blocks of {}, FULL first), TSC rate {:.1f} ticks/us -> {}", ARMED_PRESENTS,
                                        ARMED_PRESENTS / AB_BLOCK_PRESENTS, AB_BLOCK_PRESENTS, ticks_per_us, CAPTURE_LOG_PATH)
                                .c_str());
    }
  }

  if (ab.running) {
    // Sample the cycle counters of the render thread and of every worker that ran the node hook.
    const uint32_t render_id = render_thread_id.load(std::memory_order_relaxed);
    if (ab.render_handle == nullptr && render_id != 0) ab.render_handle = OpenThread(THREAD_QUERY_LIMITED_INFORMATION, FALSE, render_id);
    const uint32_t workers = std::min(worker_count.load(std::memory_order_relaxed), MAX_WORKER_THREADS);
    uint64_t worker_cycles = 0;
    for (uint32_t i = 0; i < workers; i++) {
      if (ab.worker_handles[i] == nullptr) ab.worker_handles[i] = OpenThread(THREAD_QUERY_LIMITED_INFORMATION, FALSE, worker_nodes[i].thread_id.load(std::memory_order_relaxed));
      worker_cycles += ThreadCycles(ab.worker_handles[i]);
    }
    const uint64_t render_cycles = ThreadCycles(ab.render_handle);

    if (ab.has_sample) {
      // The interval that just ended ran in the state chosen for it at the previous present; the first frames of a block are discarded.
      const uint32_t interval = ab.interval;
      const CaptureMode mode = AbModeForInterval(interval);
      if (interval % AB_BLOCK_PRESENTS >= AB_DISCARD_FRAMES) {
        const double render_us = static_cast<double>(render_cycles - ab.last_render_cycles) / ticks_per_us;
        const double worker_us = static_cast<double>(worker_cycles - ab.last_worker_cycles) / ticks_per_us;
        const double interval_us = static_cast<double>(qpc.QuadPart - ab.last_qpc) / qpc_ticks_per_us;
        for (AbBucket* bucket : {&ab.block, &ab.totals[static_cast<size_t>(mode)]}) {
          bucket->render_us += render_us;
          bucket->worker_us += worker_us;
          bucket->interval_us += interval_us;
          bucket->frames++;
        }
      }
      if ((interval + 1) % AB_BLOCK_PRESENTS == 0) {
        WriteAbBucket(std::format("block {} {}", interval / AB_BLOCK_PRESENTS, MODE_NAMES[static_cast<size_t>(mode)]).c_str(), ab.block);
        ab.block = {};
      }
      ab.interval++;
    }
    ab.has_sample = true;
    ab.last_qpc = qpc.QuadPart;
    ab.last_render_cycles = render_cycles;
    ab.last_worker_cycles = worker_cycles;

    if (ab.interval >= ARMED_PRESENTS) {
      uint32_t table_draws = 0;
      for (uint32_t i = 0; i < vs_record_count; i++) {
        const VsRecord& vs = vs_records[i];
        table_draws += vs.draws;
        std::fprintf(capture_file, "vs %#010x: draws=%u with_ps=%u no_ps=%u uses_viewproj=%d palette_hit=%u palette_miss=%u spawn_invalid=%u\n", vs.hash.load(),
                     vs.draws, vs.draws_with_ps, vs.draws - vs.draws_with_ps, static_cast<int>(vs.view_proj_used), vs.palette_hits, vs.palette_misses,
                     vs.spawn_invalid);
      }
      const double full_frames = std::max<double>(timing_frames, 1.0);
      std::fprintf(capture_file,
                   "FULL frame counters (per printed frame): unmaps=%.0f unmaps_vs_material=%.0f consumed=%.0f consumed_same_vs=%.0f maps_material_vs=%.0f "
                   "pending_miss_at_unmap=%.0f node_probe_avg=%.2f node_multi_cell=%.0f palette_vs_c271x=%.1f node_fallbacks=%.0f fallback_hits=%.0f late_index_builds=%.1f index_records=%.0f node_index_build_us=%.1f blend_queries=%.1f rtv1_rebinds=%.2f b0_writes=%.1f\n",
                   timing_sum.unmaps / full_frames, timing_sum.unmaps_vs_material / full_frames, timing_sum.consumed_draws / full_frames,
                   timing_sum.consumed_same_vs / full_frames, timing_sum.maps_material_vs / full_frames, timing_sum.pending_miss_at_unmap / full_frames,
                   (timing_sum.node_lookups != 0 ? static_cast<double>(timing_sum.node_probes) / timing_sum.node_lookups : 0.0), timing_sum.node_multi_cell / full_frames,
                   timing_sum.palette_vs_c271x / full_frames, timing_sum.node_fallbacks / full_frames, timing_sum.fallback_hits / full_frames, timing_sum.late_index_builds / full_frames,
                   timing_sum.index_records / full_frames, static_cast<double>(timing_sum.index_build) / ticks_per_us / full_frames,
                   timing_sum.blend_queries / full_frames, timing_sum.rtv1_rebinds / full_frames, timing_sum.b0_writes / full_frames);
      std::fprintf(capture_file, "totals: table_draws=%u sum_frame_material_draws=%llu\n", table_draws, static_cast<unsigned long long>(sum_frame_material_draws));
      const AbBucket& off = ab.totals[static_cast<size_t>(CaptureMode::kOff)];
      const double off_n = std::max<double>(off.frames, 1.0);
      const GpuBucket& gpu_off = gpu_timing.totals[static_cast<size_t>(CaptureMode::kOff)];
      const double gpu_off_n = std::max<double>(gpu_off.frames, 1.0);
      const double gpu_off_fill_n = std::max<double>(gpu_off.fill_frames, 1.0);
      const GpuBucket& gpu_capture_only = gpu_timing.totals[static_cast<size_t>(CaptureMode::kCaptureOnly)];
      const double capture_only_main_n = std::max<double>(gpu_capture_only.main_frames, 1.0);
      for (uint32_t mode = 0; mode < ABLATION_MODES; mode++) {
        const AbBucket& bucket = ab.totals[mode];
        const double n = std::max<double>(bucket.frames, 1.0);
        WriteAbBucket(std::format("summary {}", MODE_NAMES[mode]).c_str(), bucket);
        std::fprintf(capture_file, "summary %s minus OFF: render_thread_us=%+.1f worker_us=%+.1f present_interval_us=%+.1f\n", MODE_NAMES[mode], bucket.render_us / n - off.render_us / off_n,
                     bucket.worker_us / n - off.worker_us / off_n, bucket.interval_us / n - off.interval_us / off_n);
        const GpuBucket& gpu_bucket = gpu_timing.totals[mode];
        const double gpu_n = std::max<double>(gpu_bucket.frames, 1.0);
        const double main_n = std::max<double>(gpu_bucket.main_frames, 1.0);
        const double fill_n = std::max<double>(gpu_bucket.fill_frames, 1.0);
        std::fprintf(capture_file, "summary %s gpu: frames=%u gpu_frame_us=%.1f gpu_main_us=%.1f (frames=%u) gpu_fill_us=%.1f (frames=%u)\n", MODE_NAMES[mode], gpu_bucket.frames,
                     gpu_bucket.frame_us / gpu_n, gpu_bucket.main_us / main_n, gpu_bucket.main_frames, gpu_bucket.fill_us / fill_n, gpu_bucket.fill_frames);
        const double main_vs_capture_only = gpu_bucket.main_us / main_n - gpu_capture_only.main_us / capture_only_main_n;
        std::fprintf(capture_file, "summary %s gpu minus OFF: gpu_frame_us=%+.1f gpu_fill_us=%+.1f; gpu_main_us minus CAPTURE-ONLY=%+.1f (OFF has no main-pass start: gpu_main_us n/a)\n",
                     MODE_NAMES[mode], gpu_bucket.frame_us / gpu_n - gpu_off.frame_us / gpu_off_n, gpu_bucket.fill_us / fill_n - gpu_off.fill_us / gpu_off_fill_n, main_vs_capture_only);
      }
      std::fprintf(capture_file, "gpu timing: disjoint_ever_reported=%d slots_read=%u slots_dropped=%u\n", static_cast<int>(gpu_timing.disjoint_seen), gpu_timing.slots_read,
                   gpu_timing.slots_dropped);
      reshade::log::message(reshade::log::level::info, std::format("deadrising: mv gpu timing disjoint ever reported: {} ({} slots read, {} dropped)", gpu_timing.disjoint_seen,
                                                                   gpu_timing.slots_read, gpu_timing.slots_dropped).c_str());
      const float delta_max = delta_max_deviation.load(std::memory_order_relaxed);
      std::fprintf(capture_file, "delta_max_deviation=%.6g\n", delta_max);
      reshade::log::message(reshade::log::level::info, std::format("deadrising: mv gXfPrevWorld delta max |D - I| this arm = {:.6g}", delta_max).c_str());
      std::fclose(capture_file);
      capture_file = nullptr;
      CloseHandle(ab.render_handle);
      for (HANDLE handle : ab.worker_handles) {
        if (handle != nullptr) CloseHandle(handle);
      }
      ab = {};
      gpu_timing.armed.store(false);
      armed_presents.store(0);
      ab_off.store(false);
      ab_warmup.store(false);
      capture_mode.store(CaptureMode::kFull);
      UpdateCaptureActive();
      reshade::log::message(reshade::log::level::info, "deadrising: mv logger finished");
    } else {
      // State for the interval that starts now: ON in even blocks.
      const CaptureMode next = AbModeForInterval(ab.interval);
      if (ab.interval % AB_BLOCK_PRESENTS == 0) {
        // A new block: the render thread discards its frame state so modes do not inherit each other's.
        capture_mode.store(next);
        activation_count.fetch_add(1, std::memory_order_relaxed);
      }
      // The block's last frame ended at this present: the last FULL block is the final one with capture on.
      const uint32_t ended = ab.interval - 1;
      if (ab.interval != 0 && AbModeForInterval(ended) == CaptureMode::kFull && ended % AB_BLOCK_PRESENTS == AB_BLOCK_PRESENTS - 1 &&
          ended + ABLATION_MODES * AB_BLOCK_PRESENTS >= ARMED_PRESENTS) {
        mv_evidence_requested.store(true, std::memory_order_relaxed);
      }
      ab_warmup.store(ab.interval % AB_BLOCK_PRESENTS < AB_DISCARD_FRAMES);
      gpu_timing.next_mode.store(static_cast<uint32_t>(next));
      gpu_timing.next_counted.store(ab.interval % AB_BLOCK_PRESENTS >= AB_DISCARD_FRAMES);
      ab_off.store(next == CaptureMode::kOff);
      UpdateCaptureActive();
    }
  }
  frame_signal.fetch_add(1, std::memory_order_relaxed);
  gpu_timing.present_count.fetch_add(1, std::memory_order_relaxed);
}

}  // namespace deadrising_mv
