/*
 * Copyright (C) 2026 Carlos Lopez
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include <include/reshade.hpp>

#include <d3d11.h>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <format>
#include <string>

#include "./mv_fill.hpp"

// Frame pair capture for validating the motion vectors offline (re\velocity\validate_mv.py). After the "Capture MV pairs" button,
// PAIR_COUNT pairs are taken PAIR_SPACING apart, the first PAIR_START_DELAY after the click. A pair is two consecutive frames: at
// the fill point of N-1 the scene RGBA16F target is copied; at the fill point of N the scene target, the final MV texture and the
// scene depth are copied. The staging copies are mapped two frames later and written to runtime\pair<k>_*.bin and pair<k>.json.
namespace deadrising_mv {

namespace internal {

constexpr uint32_t PAIR_COUNT = 4;
constexpr double PAIR_START_DELAY = 1.5;
constexpr double PAIR_SPACING = 0.75;
constexpr uint64_t PAIR_RESOLVE_FRAMES = 2;
constexpr uint32_t DXGI_FORMAT_R16G16B16A16_FLOAT_VALUE = 10;
constexpr uint32_t DXGI_FORMAT_R32_FLOAT_VALUE = 41;
constexpr const char* PAIR_DIR = R"(C:\Stuff\RenoDX\deadrising\re\velocity\runtime\)";

struct PairTexture {
  ID3D11Texture2D* staging;
  uint32_t width;
  uint32_t height;
  uint32_t format;  // header format (DXGI value)
  uint32_t bytes_per_pixel;
};

struct PairState {
  std::atomic<bool> requested;
  bool armed;
  uint32_t index;  // next pair to capture
  std::chrono::steady_clock::time_point due;
  bool have_prev;
  uint64_t prev_frame;
  uint64_t cur_frame;
  bool pending_write;
  bool reset;
  bool has_depth;
  std::array<float, 16> cur_view_proj;
  std::array<float, 16> prev_view_proj;
  bool has_matrices;
  PairTexture prev;
  PairTexture cur;
  PairTexture mv;
  PairTexture depth;
  CandidateSnapshot prev_candidates;  // every distinct c0..c3 of the frame (votes so far at its fill point)
  CandidateSnapshot cur_candidates;
};
inline PairState pairs;

inline void ReleasePairTexture(PairTexture* texture) {
  if (texture->staging != nullptr) texture->staging->Release();
  *texture = {};
}

inline void ReleasePairTextures() {
  for (PairTexture* texture : {&pairs.prev, &pairs.cur, &pairs.mv, &pairs.depth}) ReleasePairTexture(texture);
}

inline bool CopyToPairStaging(ID3D11DeviceContext* context, uint64_t resource, uint32_t format, uint32_t bytes_per_pixel, PairTexture* out) {
  if (resource == 0) return false;
  auto* source = reinterpret_cast<ID3D11Texture2D*>(resource);
  D3D11_TEXTURE2D_DESC desc;
  source->GetDesc(&desc);
  desc.Usage = D3D11_USAGE_STAGING;
  desc.BindFlags = 0;
  desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
  desc.MiscFlags = 0;
  ID3D11Device* native_device = nullptr;
  source->GetDevice(&native_device);
  if (native_device == nullptr) return false;
  const bool created = SUCCEEDED(native_device->CreateTexture2D(&desc, nullptr, &out->staging));
  native_device->Release();
  if (!created) return false;
  context->CopyResource(out->staging, source);
  out->width = desc.Width;
  out->height = desc.Height;
  out->format = format;
  out->bytes_per_pixel = bytes_per_pixel;
  return true;
}

inline bool WritePairTexture(ID3D11DeviceContext* context, PairTexture* texture, const std::string& path) {
  if (texture->staging == nullptr) return false;
  D3D11_MAPPED_SUBRESOURCE mapped;
  if (FAILED(context->Map(texture->staging, 0, D3D11_MAP_READ, 0, &mapped))) return false;
  std::FILE* file = nullptr;
  const bool opened = fopen_s(&file, path.c_str(), "wb") == 0 && file != nullptr;
  if (opened) {
    const std::array<uint32_t, 4> header = {texture->width, texture->height, texture->format, 0};
    std::fwrite(header.data(), sizeof(uint32_t), header.size(), file);
    for (uint32_t y = 0; y < texture->height; y++) {
      std::fwrite(static_cast<const uint8_t*>(mapped.pData) + static_cast<size_t>(y) * mapped.RowPitch, texture->bytes_per_pixel, texture->width, file);
    }
    std::fclose(file);
  }
  context->Unmap(texture->staging, 0);
  return opened;
}

inline void WritePair(ID3D11DeviceContext* context) {
  const uint32_t k = pairs.index;
  const std::string base = std::format("{}pair{}", PAIR_DIR, k);
  bool ok = WritePairTexture(context, &pairs.prev, base + "_prev.bin") && WritePairTexture(context, &pairs.cur, base + "_cur.bin")
            && WritePairTexture(context, &pairs.mv, base + "_mv.bin");
  if (pairs.has_depth) ok = WritePairTexture(context, &pairs.depth, base + "_depth.bin") && ok;

  std::FILE* json = nullptr;
  if (fopen_s(&json, (base + ".json").c_str(), "wb") == 0 && json != nullptr) {
    const auto matrix = [json](const char* name, const std::array<float, 16>& values, bool valid) {
      std::fprintf(json, "  \"%s\": ", name);
      if (!valid) {
        std::fputs("null", json);
      } else {
        std::fputc('[', json);
        for (uint32_t i = 0; i < 16; i++) std::fprintf(json, "%s%.9g", (i == 0 ? "" : ", "), static_cast<double>(values[i]));
        std::fputc(']', json);
      }
    };
    std::fprintf(json, "{\n  \"pair\": %u,\n  \"prev_frame\": %llu,\n  \"cur_frame\": %llu,\n  \"width\": %u,\n  \"height\": %u,\n  \"reset\": %s,\n  \"has_depth\": %s,\n", k,
                 static_cast<unsigned long long>(pairs.prev_frame), static_cast<unsigned long long>(pairs.cur_frame), pairs.cur.width, pairs.cur.height,
                 (pairs.reset ? "true" : "false"), (pairs.has_depth ? "true" : "false"));
    std::fputs("  \"matrix_layout\": \"row-major, clip = M * (x, y, z, 1)\",\n", json);
    matrix("cur_view_proj", pairs.cur_view_proj, pairs.has_matrices);
    std::fputs(",\n", json);
    matrix("prev_view_proj", pairs.prev_view_proj, pairs.has_matrices);
    const auto candidates = [json, &matrix](const char* name, const CandidateSnapshot& snapshot) {
      std::fprintf(json, ",\n  \"%s\": [", name);
      for (uint32_t i = 0; i < snapshot.count; i++) {
        const CameraCandidate& candidate = snapshot.items[i];
        std::fprintf(json, "%s\n    {\"leader\": %s, \"votes\": %u, \"draws\": %u, \"targets\": [", (i == 0 ? "" : ","), (static_cast<int32_t>(i) == snapshot.leader ? "true" : "false"), candidate.votes, candidate.votes);
        for (uint32_t target = 0; target < candidate.target_count; target++) {
          std::fprintf(json, "%s{\"rtv0\": \"%#llx\", \"viewport\": [%g, %g]}", (target == 0 ? "" : ", "), static_cast<unsigned long long>(candidate.rtv0[target]),
                       static_cast<double>(candidate.viewport[target][0]), static_cast<double>(candidate.viewport[target][1]));
        }
        std::fputs("], ", json);
        matrix("matrix", candidate.matrix, true);
        std::fputc('}', json);
      }
      std::fputs("\n  ]", json);
    };
    candidates("prev_candidates", pairs.prev_candidates);
    candidates("cur_candidates", pairs.cur_candidates);
    std::fputs("\n}\n", json);
    std::fclose(json);
  } else {
    ok = false;
  }
  reshade::log::message(reshade::log::level::info,
                        std::format("deadrising: mv pair {} {} (frames {}/{}, {}x{}, reset {}, depth {}) -> {}", k, (ok ? "written" : "write FAILED"), pairs.prev_frame, pairs.cur_frame,
                                    pairs.cur.width, pairs.cur.height, pairs.reset, pairs.has_depth, base)
                            .c_str());
  ReleasePairTextures();
}

}  // namespace internal

// Advanced button: schedules the pair captures.
inline void RequestPairCapture() {
  internal::pairs.requested.store(true, std::memory_order_relaxed);
}

// Call right after RunFill at the depth resolve draw (the fill point). Does nothing until a capture was requested.
inline void OnPairFillPoint(reshade::api::command_list* cmd_list) {
  using namespace internal;
  static uint64_t last_frame = UINT64_MAX;
  if (!capture_active.load(std::memory_order_relaxed) || !OnRenderThread() || last_frame == render.frame) return;
  last_frame = render.frame;
  reshade::api::device* device = cmd_list->get_device();
  if (device->get_api() != reshade::api::device_api::d3d11) return;
  auto* context = reinterpret_cast<ID3D11DeviceContext*>(cmd_list->get_native());
  const auto now = std::chrono::steady_clock::now();

  if (pairs.requested.exchange(false, std::memory_order_relaxed)) {
    ReleasePairTextures();
    pairs.armed = true;
    candidate_diag.store(true, std::memory_order_relaxed);
    pairs.index = 0;
    pairs.have_prev = false;
    pairs.pending_write = false;
    pairs.due = now + std::chrono::duration_cast<std::chrono::steady_clock::duration>(std::chrono::duration<double>(PAIR_START_DELAY));
    reshade::log::message(reshade::log::level::info, std::format("deadrising: mv pair capture armed ({} pairs, first in {} s)", PAIR_COUNT, PAIR_START_DELAY).c_str());
  }
  if (!pairs.armed) return;

  if (pairs.pending_write) {
    if (render.frame < pairs.cur_frame + PAIR_RESOLVE_FRAMES) return;
    WritePair(context);
    pairs.pending_write = false;
    pairs.index++;
    pairs.due = now + std::chrono::duration_cast<std::chrono::steady_clock::duration>(std::chrono::duration<double>(PAIR_SPACING));
    if (pairs.index >= PAIR_COUNT) {
      pairs.armed = false;
      candidate_diag.store(false, std::memory_order_relaxed);
      reshade::log::message(reshade::log::level::info, "deadrising: mv pair capture finished");
    }
    return;
  }
  if (now < pairs.due && !pairs.have_prev) return;

  // A usable frame has this frame's scene target (the main pass's RTV0) and a final MV texture written by the fill pass.
  const bool usable = render.scene_rtv_frame == render.frame && render.scene_rtv_is_scene && FinalMvView().handle != 0;
  const uint64_t scene_resource = (usable ? device->get_resource_from_view(reshade::api::resource_view{render.scene_rtv}).handle : 0);

  if (!pairs.have_prev) {
    if (scene_resource != 0 && CopyToPairStaging(context, scene_resource, DXGI_FORMAT_R16G16B16A16_FLOAT_VALUE, 8, &pairs.prev)) {
      pairs.have_prev = true;
      pairs.prev_frame = render.frame;
      pairs.prev_candidates = SnapshotCandidates();
    } else {
      ReleasePairTexture(&pairs.prev);
    }
    return;
  }

  pairs.have_prev = false;
  if (render.frame != pairs.prev_frame + 1 || scene_resource == 0) {
    ReleasePairTextures();  // not consecutive, or no scene this frame: try again next frame
    reshade::log::message(reshade::log::level::info, std::format("deadrising: mv pair {} retry (prev frame {}, frame {}, scene {})", pairs.index, pairs.prev_frame, render.frame, scene_resource != 0).c_str());
    return;
  }
  const bool has_depth = fill.depth_resource != 0;
  const bool copied = CopyToPairStaging(context, scene_resource, DXGI_FORMAT_R16G16B16A16_FLOAT_VALUE, 8, &pairs.cur)
                      && CopyToPairStaging(context, fill.final_resource.handle, DXGI_FORMAT_R16G16_FLOAT_VALUE, 4, &pairs.mv)
                      && (!has_depth || CopyToPairStaging(context, fill.depth_resource, DXGI_FORMAT_R32_FLOAT_VALUE, 4, &pairs.depth));
  if (!copied) {
    ReleasePairTextures();
    reshade::log::message(reshade::log::level::warning, std::format("deadrising: mv pair {} copy failed at frame {}", pairs.index, render.frame).c_str());
    return;
  }
  pairs.cur_frame = render.frame;
  pairs.cur_candidates = SnapshotCandidates();
  pairs.reset = MvResetThisFrame();
  pairs.has_depth = has_depth;
  const float* current_camera = CurViewProj();
  const float* previous_camera = PrevViewProj();
  pairs.has_matrices = current_camera != nullptr && previous_camera != nullptr;
  if (pairs.has_matrices) {
    std::copy_n(current_camera, 16, pairs.cur_view_proj.begin());
    std::copy_n(previous_camera, 16, pairs.prev_view_proj.begin());
  }
  pairs.pending_write = true;
}

inline void OnPairsDestroyDevice(reshade::api::device*) {
  internal::ReleasePairTextures();
  internal::pairs.armed = false;
  internal::pairs.have_prev = false;
  internal::pairs.pending_write = false;
}

}  // namespace deadrising_mv
