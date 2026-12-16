/*
 * Copyright (C) 2024 Carlos Lopez
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include <windows.h>

#include <include/reshade.hpp>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <format>
#include <vector>

#include "../../mods/shader.hpp"
#include "./patch_constants.hpp"
#include "./title.hpp"

#ifndef TELLTALE_DXP
#define TELLTALE_DXP 0
#endif

#if TELLTALE_DXP
#include "./tonemap_patch_dxp.hpp"
#endif

// Runs the Luma 1 tonemap recipes (DXP, https://github.com/Izueh/DirectXShaderPatcher, MIT) on a title's pixel shaders when the game
// creates them. HDR output only: the recipes lift the tonemap's clamp at SDR white, behind an `display_mode == 1` test on the mod's
// injection buffer (ShaderInjectData in shared.h), so an SDR result is the vanilla instruction. The recipe sources live in
// recipes/*.yml and are embedded by CMakeLists.txt (embed/tonemap_recipes.h). Everything that touches DXP lives in tonemap_patch.cpp.
//
// Cost: running DXP on a shader costs 0.3 to 4 ms, so a byte scan (HasCandidate) rejects shaders that cannot match first. The create
// callback in light_cap.hpp calls HasCandidate and Apply; this file registers nothing itself. The patched bytecode reads cb13, which the
// create callback hands to patch_constants.hpp so the injection buffer is bound for the pipeline.
//
// Batman also runs the FX Highlights recipe (recipes/batman_fx_highlights_hdr.recipe.yml) on the particle/FX shaders: it expands their
// brightest texels by ShaderInjectData::fx_highlight_boost (1 = vanilla), HDR only. Apply tries it when the tonemap recipe does not match, and
// flags that pipeline with the FX recipe's name (patch_constants::OverrideNextReason) so the UI phase logic, which compares the flagged
// reason with RecipeName() (the tonemap recipe), does not take FX draws for tonemap variants.
//
// Dev switch (ReShade.ini): [renodx-telltale-dev] TonemapRecipes=0 turns the recipes off (default 1). Read once at attach.
//
// Call Use(fdw_reason, custom_shaders) from DllMain (any point after custom_shaders is built). A hash the title registers as a custom
// shader keeps its replacement and is never patched here.
namespace telltale::tonemap_patch {

namespace internal {

constexpr const char* CONFIG_SECTION = "renodx-telltale-dev";
constexpr const char* CONFIG_KEY = "TonemapRecipes";

static bool registered = false;
static std::atomic_bool active = false;
static const char* recipe_name = "";
static bool dxp_fx_loaded = false;
static const renodx::mods::shader::CustomShaders* custom_shaders = nullptr;

static std::atomic_uint32_t matched_count = 0;
static std::atomic_uint32_t fx_matched_count = 0;
static std::atomic_uint32_t skipped_custom_count = 0;

}  // namespace internal

inline bool Active() {
  return internal::active.load(std::memory_order_relaxed);
}

inline uint32_t MatchedCount() {
  return internal::matched_count.load(std::memory_order_relaxed);
}

// Shaders the FX Highlights recipe rewrote (Batman only)
inline uint32_t FXMatchedCount() {
  return internal::fx_matched_count.load(std::memory_order_relaxed);
}

inline uint32_t SkippedCustomCount() {
  return internal::skipped_custom_count.load(std::memory_order_relaxed);
}

inline const char* RecipeName() {
  return internal::recipe_name;
}

// Parses the title's recipe. Returns false (recipes stay off) when DXP is not linked, the title has no recipe, or the recipe is invalid.
inline bool Load(Title title, const renodx::mods::shader::CustomShaders* custom_shaders) {
#if TELLTALE_DXP
  const char* name = dxp::Load(title);
  if (name == nullptr) return false;
  internal::recipe_name = name;
  internal::dxp_fx_loaded = dxp::Name(dxp::Kind::FX_HIGHLIGHTS) != nullptr;
  internal::custom_shaders = custom_shaders;
  internal::active.store(true, std::memory_order_relaxed);
  return true;
#else
  return false;
#endif
}

namespace internal {

constexpr uint32_t CANDIDATE_TONEMAP = 1;
constexpr uint32_t CANDIDATE_FX = 2;

// Which recipes a pixel shader container could match. Tonemap: it reads the clamp / DOF constants (cb0|cb1 element 37 or 40) or the
// levels pair (two cb1[10] reads in a row). FX Highlights (Batman, when loaded): it reads cb1[6] (the final scale), cb2[5] (the fog) and
// cb0[0] (the desaturation). Constant buffer operands encode as the words (slot, element) in a row, on 4 byte boundaries.
// Cheap (a word scan, the same cost class as light_cap::HasCapCandidate); a hit only means DXP is worth running.
inline uint32_t Candidates(const uint8_t* container, size_t size) {
  const bool fx_loaded = dxp_fx_loaded;
  const size_t word_count = size / sizeof(uint32_t);
  if (word_count < 5) return 0;

  const auto load_word = [container](size_t index) {
    uint32_t word = 0;
    std::memcpy(&word, container + index * sizeof(uint32_t), sizeof(word));
    return word;
  };
  uint32_t mask = 0;
  bool fog = false;
  bool scale = false;
  bool desaturation = false;
  // A stripped shader ends at its ret, so the last operand can sit in the final words: only the pair itself must fit
  for (size_t index = 0; index + 1 < word_count; index++) {
    const uint32_t slot = load_word(index);
    if (slot > 2) continue;
    const uint32_t element = load_word(index + 1);
    if ((slot == 0 || slot == 1) && (element == 37 || element == 40)) mask |= CANDIDATE_TONEMAP;
    if (slot == 1 && element == 10 && index + 4 < word_count && load_word(index + 3) == 1 && load_word(index + 4) == 10) mask |= CANDIDATE_TONEMAP;
    if (fx_loaded) {
      fog |= (slot == 2 && element == 5);
      scale |= (slot == 1 && element == 6);
      desaturation |= (slot == 0 && element == 0);
    }
  }
  if (fog && scale && desaturation) mask |= CANDIDATE_FX;
  return mask;
}

}  // namespace internal

// Whether a pixel shader container could match a recipe (see internal::Candidates)
inline bool HasCandidate(const uint8_t* container, size_t size) {
  if (!internal::active.load(std::memory_order_relaxed)) return false;
  return internal::Candidates(container, size) != 0;
}

// Runs the recipe on one shader container. original_hash is the CRC32 of the bytecode the game passed (a registered custom shader is
// skipped). Returns true and fills *patched when the recipe rewrote the shader.
inline bool Apply(uint32_t original_hash, const uint8_t* container, size_t size, std::vector<uint8_t>* patched) {
#if TELLTALE_DXP
  if (internal::custom_shaders != nullptr && internal::custom_shaders->contains(original_hash)) {
    internal::skipped_custom_count.fetch_add(1, std::memory_order_relaxed);
    return false;
  }
  const uint32_t candidates = internal::Candidates(container, size);
  if ((candidates & internal::CANDIDATE_TONEMAP) != 0 && dxp::Run(dxp::Kind::TONEMAP, original_hash, container, size, patched)) {
    internal::matched_count.fetch_add(1, std::memory_order_relaxed);
    return true;
  }
  if ((candidates & internal::CANDIDATE_FX) != 0 && dxp::Run(dxp::Kind::FX_HIGHLIGHTS, original_hash, container, size, patched)) {
    internal::fx_matched_count.fetch_add(1, std::memory_order_relaxed);
    patch_constants::OverrideNextReason(dxp::Name(dxp::Kind::FX_HIGHLIGHTS));
    return true;
  }
  return false;
#else
  return false;
#endif
}

inline void Use(DWORD fdw_reason, const renodx::mods::shader::CustomShaders& custom_shaders) {
  switch (fdw_reason) {
    case DLL_PROCESS_ATTACH: {
      if (CurrentTitle() == Title::UNKNOWN) break;

#if TELLTALE_DXP
      int enabled = 1;
      reshade::get_config_value(nullptr, internal::CONFIG_SECTION, internal::CONFIG_KEY, enabled);
      if (enabled == 0) {
        reshade::log::message(reshade::log::level::info, "telltale: tonemap recipes off, [renodx-telltale-dev] TonemapRecipes=0");
        break;
      }
      if (Load(CurrentTitle(), &custom_shaders)) {
        reshade::log::message(
            reshade::log::level::info, std::format("telltale: tonemap recipe {} loaded (HDR only)", internal::recipe_name).c_str());
        internal::registered = true;
      }
#else
      reshade::log::message(reshade::log::level::info, "telltale: tonemap recipes unavailable, built without DXP (TELLTALE_DXP=0)");
#endif
      break;
    }
    case DLL_PROCESS_DETACH:
      if (!internal::registered) break;
      internal::registered = false;
      internal::active.store(false, std::memory_order_relaxed);
#if TELLTALE_DXP
      dxp::Unload();
#endif
      break;
  }
}

}  // namespace telltale::tonemap_patch
