/*
 * Copyright (C) 2024 Carlos Lopez
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include <algorithm>
#include <cctype>
#include <string>

#include "../../utils/platform.hpp"

namespace telltale {

enum class Title {
  UNKNOWN,
  BATMAN_S1,
  BATMAN_S2,
  WALKING_DEAD_DEFINITIVE,
};

inline const std::string& CurrentExeName() {
  static const std::string exe_name = renodx::utils::platform::GetCurrentProcessPath().filename().string();
  return exe_name;
}

inline Title CurrentTitle() {
  static const Title title = [] {
    std::string lowercase_exe_name = CurrentExeName();
    std::ranges::transform(lowercase_exe_name, lowercase_exe_name.begin(),
                           [](unsigned char character) { return static_cast<char>(std::tolower(character)); });
    if (lowercase_exe_name == "batman.exe") return Title::BATMAN_S1;
    if (lowercase_exe_name == "batman2.exe") return Title::BATMAN_S2;
    if (lowercase_exe_name == "wdc.exe") return Title::WALKING_DEAD_DEFINITIVE;
    return Title::UNKNOWN;
  }();
  return title;
}

inline const char* DisplayName(Title title) {
  switch (title) {
    case Title::BATMAN_S1:
      return "Batman: The Telltale Series";
    case Title::BATMAN_S2:
      return "Batman: The Enemy Within";
    case Title::WALKING_DEAD_DEFINITIVE:
      return "The Walking Dead: The Telltale Definitive Series";
    case Title::UNKNOWN:
      break;
  }
  return "Unknown";
}

}  // namespace telltale
