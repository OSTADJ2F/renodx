/*
 * Copyright (C) 2024 Carlos Lopez
 * SPDX-License-Identifier: MIT
 */

#pragma once

// User settings for the DLSS (DLAA) feature. settings.hpp writes them, dlaa.hpp reads them. Values are floats like every RenoDX setting value.
namespace telltale::features {

inline float dlaa = 0.f;             // 0 = game anti-aliasing, 1 = DLAA
inline float dlaa_preset = 0.f;      // 0 = default, then E, F, J, K, L, M (the labels of the setting)
inline float rcas_sharpness = 0.5f;  // 0-1, applied after DLAA only

}  // namespace telltale::features
