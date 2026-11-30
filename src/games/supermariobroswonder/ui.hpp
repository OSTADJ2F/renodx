/*
 * Copyright (C) 2026 Carlos Lopez
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include <algorithm>
#include <cstdint>

#include <deps/imgui/imgui.h>

// TODO: placeholder Mario red and yellow; sample the real colors from the official key art.
namespace supermariobroswonder_ui {

// Main color, used for active status markers.
constexpr ImU32 MARIO_RED = IM_COL32(230, 0, 18, 255);
// Accent color, used for inactive status markers.
constexpr ImU32 WONDER_YELLOW = IM_COL32(255, 213, 0, 255);
constexpr ImU32 LOGO_WHITE = IM_COL32(253, 252, 251, 255);

// 0xRRGGBB values for Setting::tint, which recolors sliders, buttons and section headers.
constexpr uint32_t TINT_RED = 0xE60012;
constexpr uint32_t TINT_YELLOW = 0xFFD500;

inline ImU32 WithAlpha(ImU32 color, float alpha) {
  const float scaled = static_cast<float>((color >> IM_COL32_A_SHIFT) & 0xFF) * std::clamp(alpha, 0.f, 1.f);
  return (color & ~IM_COL32_A_MASK) | (static_cast<ImU32>(scaled) << IM_COL32_A_SHIFT);
}

}  // namespace supermariobroswonder_ui
