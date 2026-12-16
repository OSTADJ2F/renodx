/*
 * Copyright (C) 2024 Carlos Lopez
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

#include "./title.hpp"

// Interface to tonemap_patch.cpp, the only translation unit that includes DXP (its headers need C++23, the addon builds as C++20).
// No DXP types cross it, and it includes none of the mod headers.
namespace telltale::tonemap_patch::dxp {

enum class Kind : uint8_t {
  TONEMAP,
  FX_HIGHLIGHTS,  // Batman only
};

// Parses the title's recipes. Returns the tonemap recipe's name, or nullptr when the title has none or it is invalid (logged). The FX
// recipe is loaded for Batman only; its failure is logged and leaves just that recipe off.
const char* Load(Title title);

// The name of a loaded recipe, or nullptr when that one is not loaded.
const char* Name(Kind kind);

// Runs one loaded recipe. True and *patched filled when it rewrote the shader (failures and matches are logged).
bool Run(Kind kind, uint32_t original_hash, const uint8_t* container, size_t size, std::vector<uint8_t>* patched);

void Unload();

}  // namespace telltale::tonemap_patch::dxp
