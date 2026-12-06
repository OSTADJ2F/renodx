/*
 * Copyright (C) 2026 Carlos Lopez
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include <algorithm>
#include <cstdint>

#include <deps/imgui/imgui.h>

// Palette from the Dead Rising logo and Willamette Mall signage: logo cyan, mall teal, blood red and mall amber.
namespace deadrising_ui {

constexpr ImU32 OFF_WHITE = IM_COL32(244, 246, 242, 255);

// 0xRRGGBB values for Setting::tint, which recolors sliders, buttons and section headers.
constexpr uint32_t TINT_TITLE = 0x54B4CC;
constexpr uint32_t TINT_SECTION = 0x3C9CB4;
constexpr uint32_t TINT_RESET = 0x8B1A1A;
constexpr uint32_t TINT_LINK = 0xE4A83C;

inline ImU32 WithAlpha(ImU32 color, float alpha) {
  const float scaled = static_cast<float>((color >> IM_COL32_A_SHIFT) & 0xFF) * std::clamp(alpha, 0.f, 1.f);
  return (color & ~IM_COL32_A_MASK) | (static_cast<ImU32>(scaled) << IM_COL32_A_SHIFT);
}

// Dim one-line description under a section header.
inline bool DrawCaption(const char* text) {
  ImGui::PushStyleColor(ImGuiCol_Text, WithAlpha(OFF_WHITE, 0.55f));
  ImGui::TextUnformatted(text);
  ImGui::PopStyleColor();
  ImGui::Spacing();
  return false;
}

}  // namespace deadrising_ui
