/*
 * Copyright (C) 2026 Carlos Lopez
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include <windows.h>

#include <include/reshade.hpp>

#include <atomic>
#include <cstdint>
#include <cstring>
#include <format>
#include <utility>
#include <vector>

// Runtime patches of DeadRising.exe (x64, ImageBase 0x140000000). Sites are RVAs; every write first compares the
// bytes currently in memory with what this module last wrote (initially the original), and skips on mismatch.
namespace deadrising_exe_patches {

struct Site {
  uint32_t rva;
  std::vector<uint8_t> original;
  std::vector<uint8_t> current = original;
  bool logged_skip = false;
};

// Shadow map size immediates (mov edx, imm32) of the quality switch at RVA 0x6F5DE3. Q3 has 0x1000 (narrow aspect)
// and 0x800; Q2 has 0x800 (narrow aspect, shared with Q3) and 0x400; Q1 has 0x400 and 0x200.
inline std::vector<Site> shadow_sites = {
    {.rva = 0x6F5E16, .original = {0x00, 0x10, 0x00, 0x00}},
    {.rva = 0x6F5E2D, .original = {0x00, 0x08, 0x00, 0x00}},
    {.rva = 0x6F5E34, .original = {0x00, 0x04, 0x00, 0x00}},
    {.rva = 0x6F5E46, .original = {0x00, 0x04, 0x00, 0x00}},
    {.rva = 0x6F5E50, .original = {0x00, 0x02, 0x00, 0x00}},
};

// `je` over the adaptive quality controller call (taken when mQualityControl & 0x80 is clear) becomes `jmp`.
inline std::vector<Site> quality_sites = {
    {.rva = 0x663DD3, .original = {0x74, 0x08}},
};

// Content gates of the ghost (+0x1D9) and star (+0x1DA) glare passes: `je` skip becomes NOPs.
inline std::vector<Site> flare_sites = {
    {.rva = 0x67BA20, .original = {0x74, 0x1F}},
    {.rva = 0x67BAD5, .original = {0x74, 0x28}},
};

constexpr uint32_t SRENDER_GLOBAL_RVA = 0x1CF3268;
constexpr uint32_t QUALITY_FIELD_OFFSET = 0x2741C;
constexpr int FULL_QUALITY = 2;

// Writes bytes to each site, in order. Returns the number of sites written.
inline int Write(const char* name, std::vector<Site>* sites, const std::vector<std::vector<uint8_t>>& bytes, const char* verb) {
  auto* base = reinterpret_cast<uint8_t*>(GetModuleHandleW(nullptr));
  int written = 0;
  for (size_t i = 0; i < sites->size(); i++) {
    auto& site = (*sites)[i];
    auto* address = base + site.rva;
    if (std::memcmp(address, site.current.data(), site.current.size()) != 0) {
      if (!site.logged_skip) {
        site.logged_skip = true;
        reshade::log::message(reshade::log::level::warning,
                              std::format("deadrising: patch {} skipped at RVA {:#x}: bytes differ from expected", name, site.rva).c_str());
      }
      continue;
    }
    DWORD old_protect = 0;
    if (!VirtualProtect(address, bytes[i].size(), PAGE_EXECUTE_READWRITE, &old_protect)) continue;
    std::memcpy(address, bytes[i].data(), bytes[i].size());
    FlushInstructionCache(GetCurrentProcess(), address, bytes[i].size());
    VirtualProtect(address, bytes[i].size(), old_protect, &old_protect);
    site.current = bytes[i];
    written++;
    reshade::log::message(reshade::log::level::info, std::format("deadrising: patch {} {} at RVA {:#x}", name, verb, site.rva).c_str());
  }
  return written;
}

// Applies the settings; cheap enough to call every present. shadow_size 0 = game, otherwise the map width/height.
// Returns nothing; applied state is remembered per patch and only rewritten on change.
inline void Sync(uint32_t shadow_size, bool full_quality, bool star_ghost) {
  static uint32_t applied_shadow_size = 0;
  static bool applied_quality = false;
  static bool applied_flares = false;
  static bool logged_quality_value = false;

  if (shadow_size != applied_shadow_size) {
    std::vector<std::vector<uint8_t>> bytes;
    for (const auto& site : shadow_sites) {
      if (shadow_size == 0) {
        bytes.push_back(site.original);
      } else {
        bytes.push_back({static_cast<uint8_t>(shadow_size), static_cast<uint8_t>(shadow_size >> 8),
                         static_cast<uint8_t>(shadow_size >> 16), static_cast<uint8_t>(shadow_size >> 24)});
      }
    }
    const char* verb = (shadow_size == 0 ? "restored" : "applied");
    Write("ShadowResolution", &shadow_sites, bytes, verb);
    applied_shadow_size = shadow_size;
  }

  if (full_quality != applied_quality) {
    const std::vector<std::vector<uint8_t>> bytes = {full_quality ? std::vector<uint8_t>{0xEB, 0x08} : quality_sites[0].original};
    const char* verb = (full_quality ? "applied" : "restored");
    Write("DynamicQuality", &quality_sites, bytes, verb);
    applied_quality = full_quality;
  }

  if (star_ghost != applied_flares) {
    std::vector<std::vector<uint8_t>> bytes;
    for (const auto& site : flare_sites) {
      if (star_ghost) {
        bytes.push_back({0x90, 0x90});
      } else {
        bytes.push_back(site.original);
      }
    }
    const char* verb = (star_ghost ? "applied" : "restored");
    Write("LensFlares", &flare_sites, bytes, verb);
    applied_flares = star_ghost;
  }

  if (full_quality && quality_sites[0].current != quality_sites[0].original) {
    // The controller is disabled above; this also lifts a level it already lowered before the patch landed.
    // Only once the patch is written: its byte check is what proves this exe has the field at these offsets.
    auto* base = reinterpret_cast<uint8_t*>(GetModuleHandleW(nullptr));
    auto* render = *reinterpret_cast<uint8_t**>(base + SRENDER_GLOBAL_RVA);
    if (render != nullptr) {
      auto* quality = reinterpret_cast<volatile int*>(render + QUALITY_FIELD_OFFSET);
      if (!logged_quality_value) {
        logged_quality_value = true;
        reshade::log::message(reshade::log::level::info, std::format("deadrising: mQuality first read as {}", static_cast<int>(*quality)).c_str());
      }
      if (*quality != FULL_QUALITY) {
        *quality = FULL_QUALITY;
      }
    }
  }
}

// sRender anti-aliasing fields (RE-UPSCALE-2026-12-16): [+0x8408] is the MSAA sample count used when the scene targets are created, [+0x83F4] a
// dirty-flag word whose bit 0x80 makes 0x664340 rebuild the scene targets between frames. SetAA (0x665430) is exactly `or [+0x83F4], 0x80; mov [+0x8408], count`.
constexpr uint32_t MSAA_COUNT_OFFSET = 0x8408;
constexpr uint32_t DIRTY_FLAGS_OFFSET = 0x83F4;
constexpr uint32_t DIRTY_REBUILD_TARGETS = 0x80;
constexpr uint32_t MAX_MSAA_COUNT = 16;

// True from the moment the engine's sample count was forced to 1 until the player's count is restored.
inline std::atomic<bool> msaa_forced = false;

// While an upscaler works the scene is single-sampled (the upscaler resolves aliasing itself); the player's count returns when it stops. Called every present on
// the render thread; writes only when the engine's value differs from the wanted one, so the game's saved config is never touched.
inline void SyncAntiAliasing(bool upscaler_working) {
  static uint32_t player_count = 1;
  static bool logged_null = false;
  auto* base = reinterpret_cast<uint8_t*>(GetModuleHandleW(nullptr));
  auto* render = *reinterpret_cast<uint8_t* const volatile*>(base + SRENDER_GLOBAL_RVA);
  if (render == nullptr) {
    if (!std::exchange(logged_null, true)) {
      reshade::log::message(reshade::log::level::info, "deadrising: msaa sync skipped: sRender is null");
    }
    return;
  }
  auto* count = reinterpret_cast<volatile uint32_t*>(render + MSAA_COUNT_OFFSET);
  auto* flags = reinterpret_cast<volatile LONG*>(render + DIRTY_FLAGS_OFFSET);
  const uint32_t current = *count;
  if (current == 0 || current > MAX_MSAA_COUNT) {
    static bool logged_range = false;
    if (!std::exchange(logged_range, true)) {
      reshade::log::message(reshade::log::level::warning, std::format("deadrising: msaa sync skipped: engine sample count {} out of range", current).c_str());
    }
    return;
  }
  if (upscaler_working) {
    if (current > 1) {
      player_count = current;
      *count = 1;
      InterlockedOr(flags, static_cast<LONG>(DIRTY_REBUILD_TARGETS));
      msaa_forced = true;
      reshade::log::message(reshade::log::level::info, std::format("deadrising: msaa engine sample count {} seen, forced to 1 (scene targets rebuild)", current).c_str());
    }
  } else if (msaa_forced.exchange(false)) {
    if (current == 1 && player_count > 1) {
      *count = player_count;
      InterlockedOr(flags, static_cast<LONG>(DIRTY_REBUILD_TARGETS));
      reshade::log::message(reshade::log::level::info, std::format("deadrising: msaa sample count restored to {} (scene targets rebuild)", player_count).c_str());
    } else {
      reshade::log::message(reshade::log::level::info, std::format("deadrising: msaa restore skipped: engine count is {} (player changed it), recorded {}", current, player_count).c_str());
    }
  }
}

}  // namespace deadrising_exe_patches
