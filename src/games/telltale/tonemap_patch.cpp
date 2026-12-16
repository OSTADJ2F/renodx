/*
 * Copyright (C) 2024 Carlos Lopez
 * SPDX-License-Identifier: MIT
 */

// The DXP half of tonemap_patch.hpp. DXP's headers need C++23 (std::expected) while the addon builds as C++20, so this is the only
// translation unit that includes them; CMakeLists.txt compiles it as C++23. Keep the mod headers out of here.
#if TELLTALE_DXP

#include <windows.h>

#include <include/reshade.hpp>

#include <embed/tonemap_recipes.h>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <format>
#include <memory>
#include <mutex>
#include <shared_mutex>
#include <string>
#include <string_view>
#include <unordered_set>
#include <vector>

#include <dxp/PatchOptions.hpp>
#include <dxp/sm5/Recipe.hpp>

#include "./shared.h"
#include "./tonemap_patch_dxp.hpp"

namespace telltale::tonemap_patch::dxp {

namespace {

// display_mode is the w component of its row (the recipes select .w), vanilla_hue_restore too; fx_highlight_boost is the x component of its row
static_assert(offsetof(ShaderInjectData, display_mode) % sizeof(float[4]) == 3 * sizeof(float));
static_assert(offsetof(ShaderInjectData, vanilla_hue_restore) % sizeof(float[4]) == 3 * sizeof(float));
static_assert(offsetof(ShaderInjectData, fx_highlight_boost) % sizeof(float[4]) == 0);

struct Loaded {
  const char* name = "";
  std::unique_ptr<const ::dxp::sm5::Recipe> recipe;
  ::dxp::PatchOptions options;
  std::atomic_bool failure_logged = false;
  std::shared_mutex logged_hashes_mutex;
  std::unordered_set<uint32_t> logged_hashes;
};

Loaded loaded[2];

Loaded& Get(Kind kind) {
  return loaded[static_cast<size_t>(kind)];
}

// Parses one recipe into its slot. Returns false (logged) when it is invalid.
bool Parse(Kind kind, const char* name, const unsigned char* bytes, size_t size, const char* element_name, size_t element_offset) {
  auto& entry = Get(kind);
  auto parsed = ::dxp::sm5::Recipe::ParseFromText(std::string(reinterpret_cast<const char*>(bytes), size), name);
  if (!parsed.has_value()) {
    reshade::log::message(reshade::log::level::error, std::format("telltale: recipe {} failed to parse: {}", name, parsed.error()).c_str());
    return false;
  }

  entry.name = name;
  entry.options.SetEnv("display_mode_element", static_cast<uint32_t>(offsetof(ShaderInjectData, display_mode) / sizeof(float[4])));
  entry.options.SetEnv(element_name, static_cast<uint32_t>(element_offset / sizeof(float[4])));
  entry.options.logger = [name](::dxp::LogLevel level, const std::string& message) {
    const auto log_level = (level == ::dxp::LogLevel::Error) ? reshade::log::level::error : reshade::log::level::warning;
    reshade::log::message(log_level, std::format("telltale: recipe {}: {}", name, message).c_str());
  };
  entry.recipe = std::make_unique<const ::dxp::sm5::Recipe>(std::move(*parsed));
  return true;
}

}  // namespace

const char* Load(Title title) {
  switch (title) {
    case Title::BATMAN_S1:
    case Title::BATMAN_S2:
      if (!Parse(Kind::TONEMAP, "batman_tonemap_clip_hdr", TONEMAP_RECIPE_BATMAN, sizeof(TONEMAP_RECIPE_BATMAN), "hue_restore_element",
                 offsetof(ShaderInjectData, vanilla_hue_restore))) {
        return nullptr;
      }
      if (Parse(Kind::FX_HIGHLIGHTS, "batman_fx_highlights_hdr", TONEMAP_RECIPE_BATMAN_FX, sizeof(TONEMAP_RECIPE_BATMAN_FX), "fx_boost_element",
                offsetof(ShaderInjectData, fx_highlight_boost))) {
        reshade::log::message(reshade::log::level::info, "telltale: recipe batman_fx_highlights_hdr loaded (HDR only)");
      }
      return Name(Kind::TONEMAP);
    case Title::WALKING_DEAD_DEFINITIVE:
      if (!Parse(Kind::TONEMAP, "twd_tonemap_clip_hdr", TONEMAP_RECIPE_TWD, sizeof(TONEMAP_RECIPE_TWD), "hue_restore_element",
                 offsetof(ShaderInjectData, vanilla_hue_restore))) {
        return nullptr;
      }
      return Name(Kind::TONEMAP);
    case Title::UNKNOWN:
      break;
  }
  return nullptr;
}

const char* Name(Kind kind) {
  const auto& entry = Get(kind);
  return entry.recipe ? entry.name : nullptr;
}

bool Run(Kind kind, uint32_t original_hash, const uint8_t* container, size_t size, std::vector<uint8_t>* patched) {
  auto& entry = Get(kind);
  if (!entry.recipe) return false;
  try {
    auto report = entry.recipe->Execute({container, size}, entry.options);
    if (!report.has_value()) {
      if (!entry.failure_logged.exchange(true, std::memory_order_relaxed)) {
        reshade::log::message(
            reshade::log::level::warning,
            std::format("telltale: recipe {} failed on shader 0x{:08X}: {}", entry.name, original_hash, report.error()).c_str());
      }
      return false;
    }
    if (!report->modified || report->output_bytes.empty()) return false;

    *patched = std::move(report->output_bytes);
    {
      const std::unique_lock lock(entry.logged_hashes_mutex);
      if (entry.logged_hashes.insert(original_hash).second) {
        reshade::log::message(
            reshade::log::level::info,
            std::format("telltale: recipe {} matched shader 0x{:08X} ({} -> {} bytes)", entry.name, original_hash, size, patched->size()).c_str());
      }
    }
    return true;
  } catch (const std::exception& exception) {
    if (!entry.failure_logged.exchange(true, std::memory_order_relaxed)) {
      reshade::log::message(
          reshade::log::level::warning,
          std::format("telltale: recipe {} threw on shader 0x{:08X}: {}", entry.name, original_hash, exception.what()).c_str());
    }
  }
  return false;
}

void Unload() {
  for (auto& entry : loaded) entry.recipe.reset();
}

}  // namespace telltale::tonemap_patch::dxp

#endif  // TELLTALE_DXP
