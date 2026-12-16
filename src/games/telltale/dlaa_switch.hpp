/*
 * Copyright (C) 2026 Carlos Lopez
 * SPDX-License-Identifier: MIT
 */

// DLAA switches and availability, kept free of any other telltale include except the leaf headers (features.hpp, title.hpp) so settings.hpp and
// motion_vectors.hpp can read them without a dependency cycle.
//   The normal path is the "DLSS" settings (features.hpp). Dev overrides in ReShade.ini [renodx-telltale-dev], read once:
//     Dlaa = 0 (default) off unless the setting is on, 1 = DLAA whatever the setting says.
//     DlaaMvFlip = bit 0 flips the motion vector X sign, bit 1 the Y sign (test aid for the sign check, default 0).
//     DlaaJitterFlip = bit 0 flips the jitter X sign, bit 1 the Y sign (default 0).
// DLAA runs on NVIDIA NGX directly (D3D11), so it needs nvngx_dlss.dll next to the exe and an adapter NGX reports DLSS support for.

#pragma once

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <filesystem>

#include <include/reshade.hpp>

#include "../../utils/path.hpp"
#include "./features.hpp"
#include "./title.hpp"

namespace telltale::dlaa {

inline int32_t DevConfigValue(const char* key) {
  int32_t value = 0;
  reshade::get_config_value(nullptr, "renodx-telltale-dev", key, value);
  return std::max(value, 0);
}

inline int32_t RequestedMode() {
  static const int32_t mode = DevConfigValue("Dlaa");
  return mode;
}

inline int32_t MotionVectorFlip() {
  static const int32_t flip = DevConfigValue("DlaaMvFlip");
  return flip;
}

inline int32_t JitterFlip() {
  static const int32_t flip = DevConfigValue("DlaaJitterFlip");
  return flip;
}

// The dev switch or the saved setting asks for DLAA (the setting is loaded before any caller at attach).
inline bool Wanted() {
  return RequestedMode() > 0 || features::dlaa >= 0.5f;
}

inline bool IsBatman() {
  const auto title = CurrentTitle();
  return title == Title::BATMAN_S1 || title == Title::BATMAN_S2;
}

namespace internal {

// Set by dlaa.hpp when NGX reports DLSS unsupported on this adapter (no RTX card, or an old driver).
static std::atomic_bool dlss_unsupported = false;

}  // namespace internal

// Whether the DLSS runtime is next to the exe (NGX loads it from there).
inline bool HasDlssDll() {
  static const bool present = std::filesystem::exists(renodx::utils::path::GetExecutableBasePath() / "nvngx_dlss.dll");
  return present;
}

// Whether the DLAA setting can be used (Batman, the DLL present and the adapter did not report DLSS unsupported). It decides whether the
// motion vector system runs, so the setting works live.
inline bool IsDlaaAvailable() {
  return IsBatman() && HasDlssDll() && !internal::dlss_unsupported;
}

}  // namespace telltale::dlaa
