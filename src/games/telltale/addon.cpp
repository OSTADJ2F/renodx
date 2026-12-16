/*
 * Copyright (C) 2024 Carlos Lopez
 * SPDX-License-Identifier: MIT
 */

#define ImTextureID ImU64

#define DEBUG_LEVEL_0

#include <deps/imgui/imgui.h>
#include <include/reshade.hpp>

#include <embed/shaders.h>

#include <atomic>
#include <format>
#include <sstream>

#include "../../mods/shader.hpp"
#include "../../mods/swapchain.hpp"
#include "../../utils/swapchain.hpp"
#include "./dlaa.hpp"
#include "./emissive.hpp"
#include "./light_cap.hpp"
#include "./tonemap_patch.hpp"
#include "./patch_constants.hpp"
#include "./settings.hpp"
#include "./shared.h"
#include "./title.hpp"
#include "./motion_vectors.hpp"
#include "./ui.hpp"

namespace {

renodx::mods::shader::CustomShaders custom_shaders;

reshade::api::format game_back_buffer_format = reshade::api::format::unknown;

// Log-only: records the format the game asked for before swapchain v2 changes it.
bool OnCreateSwapchain(reshade::api::device_api /*device_api*/, reshade::api::swapchain_desc& desc, void* /*hwnd*/) {
  game_back_buffer_format = desc.back_buffer.texture.format;
  return false;
}

void OnInitSwapchain(reshade::api::swapchain* swapchain, bool /*resize*/) {
  static std::atomic_bool logged = false;
  if (logged.exchange(true)) return;

  const auto back_buffer_desc = swapchain->get_device()->get_resource_desc(swapchain->get_current_back_buffer());
  std::stringstream message;
  message << "telltale: swapchain upgraded " << game_back_buffer_format << " -> " << back_buffer_desc.texture.format
          << " (back buffer clone " << reshade::api::format::r16g16b16a16_float << ")";
  reshade::log::message(reshade::log::level::info, message.str().c_str());
}

// Shader entry that logs its render target format on the first draw.
renodx::mods::shader::CustomShader MakeLoggedShader(const char* name, uint32_t crc32, std::span<const uint8_t> code) {
  auto shader = renodx::mods::shader::CreateCustomShader(crc32, code);
  shader.on_draw = [name, crc32, logged = std::make_shared<std::atomic_bool>(false)](reshade::api::command_list* cmd_list) {
    if (logged->exchange(true)) return true;

    auto* device = cmd_list->get_device();
    const auto& render_targets = renodx::utils::swapchain::GetRenderTargets(cmd_list);
    std::stringstream message;
    message << "telltale: first draw of " << name << " shader 0x" << std::hex << std::uppercase << crc32 << std::dec;
    if (render_targets.empty() || render_targets[0].handle == 0u) {
      message << ", no render target bound";
    } else {
      const auto resource_desc = device->get_resource_desc(device->get_resource_from_view(render_targets[0]));
      message << ", render target view " << device->get_resource_view_desc(render_targets[0]).format
              << " on resource " << resource_desc.texture.format << " " << resource_desc.texture.width << "x"
              << resource_desc.texture.height;
    }
    reshade::log::message(reshade::log::level::info, message.str().c_str());
    return true;
  };
  return shader;
}

renodx::mods::shader::CustomShaders BuildCustomShaders(telltale::Title title) {
  renodx::mods::shader::CustomShaders shaders;
  switch (title) {
    case telltale::Title::BATMAN_S1:
    case telltale::Title::BATMAN_S2:
      shaders.emplace(0xB63CFF4E, MakeLoggedShader("final", 0xB63CFF4E, __0xB63CFF4E));
      shaders.emplace(0x82CC606A, MakeLoggedShader("bloom prefilter", 0x82CC606A, __0x82CC606A));
      // The blur is Batman only: The Walking Dead's prefilter and composite expect the game's own blur
      shaders.emplace(0x2E83510E, MakeLoggedShader("bloom blur", 0x2E83510E, __0x2E83510E));
      shaders.emplace(0xECA88FA4, MakeLoggedShader("bloom composite", 0xECA88FA4, __0xECA88FA4));
      shaders.emplace(0xB15DACF2, MakeLoggedShader("sky", 0xB15DACF2, __0xB15DACF2));
      // Emissive Boost glow mask forwarding and the per draw Moon & Sky Highlights value
      telltale::emissive::Install(&shaders);
      break;
    case telltale::Title::WALKING_DEAD_DEFINITIVE:
      shaders.emplace(0x60C4D3EE, MakeLoggedShader("final", 0x60C4D3EE, __0x60C4D3EE));
      shaders.emplace(0x0B62302E, MakeLoggedShader("bloom prefilter", 0x0B62302E, __0x0B62302E));
      shaders.emplace(0x377DA97D, MakeLoggedShader("bloom composite", 0x377DA97D, __0x377DA97D));
      // Grade and tonemap passes (one source, tonemap.hlsli; the last four are depth of field variants from the later Telltale games)
      for (const auto& [crc32, code] : {
               std::pair<uint32_t, std::span<const uint8_t>>{0x70F2E90E, __0x70F2E90E},
               std::pair<uint32_t, std::span<const uint8_t>>{0xF0D113B3, __0xF0D113B3},
               std::pair<uint32_t, std::span<const uint8_t>>{0xB4511668, __0xB4511668},
               std::pair<uint32_t, std::span<const uint8_t>>{0x0855D3C9, __0x0855D3C9},
               std::pair<uint32_t, std::span<const uint8_t>>{0xF3B2850E, __0xF3B2850E},
               std::pair<uint32_t, std::span<const uint8_t>>{0x588F0A7D, __0x588F0A7D},
               std::pair<uint32_t, std::span<const uint8_t>>{0x70170639, __0x70170639},
               std::pair<uint32_t, std::span<const uint8_t>>{0xE5BFCF53, __0xE5BFCF53},
               std::pair<uint32_t, std::span<const uint8_t>>{0xF29AB300, __0xF29AB300},
               std::pair<uint32_t, std::span<const uint8_t>>{0x71E80209, __0x71E80209},
               std::pair<uint32_t, std::span<const uint8_t>>{0x1AF00D20, __0x1AF00D20},
               std::pair<uint32_t, std::span<const uint8_t>>{0x2A9397C5, __0x2A9397C5},
               std::pair<uint32_t, std::span<const uint8_t>>{0x0A252228, __0x0A252228},
           }) {
        shaders.emplace(crc32, MakeLoggedShader("tonemap", crc32, code));
      }
      break;
    case telltale::Title::UNKNOWN:
      break;
  }
  return shaders;
}

}  // namespace

extern "C" __declspec(dllexport) constexpr const char* NAME = "RenoDX";
extern "C" __declspec(dllexport) constexpr const char* DESCRIPTION = "RenoDX (Telltale Tool games)";

BOOL APIENTRY DllMain(HMODULE h_module, DWORD fdw_reason, LPVOID lpv_reserved) {
  const auto title = telltale::CurrentTitle();

  if (fdw_reason == DLL_PROCESS_ATTACH) {
    if (!reshade::register_addon(h_module)) return FALSE;

    if (title == telltale::Title::UNKNOWN) {
      reshade::log::message(reshade::log::level::warning,
                            std::format("telltale: unknown exe {}, mod inactive", telltale::CurrentExeName()).c_str());
    } else {
      reshade::log::message(reshade::log::level::info,
                            std::format("telltale: title={} exe={}", telltale::DisplayName(title), telltale::CurrentExeName()).c_str());
    }
  }

  if (title == telltale::Title::UNKNOWN) {
    if (fdw_reason == DLL_PROCESS_DETACH) {
      reshade::unregister_addon(h_module);
    }
    return TRUE;
  }

  switch (fdw_reason) {
    case DLL_PROCESS_ATTACH: {
      custom_shaders = BuildCustomShaders(title);

      // Earlier builds disabled ReShade's host runtime (ReShade.ini [GENERAL] Disable=1) for the D3D12 output proxy; undo what they left behind
      int32_t disabled_by_mod = 0;
      reshade::get_config_value(nullptr, "renodx-telltale-dev", "HostRuntimeDisabledByMod", disabled_by_mod);
      if (disabled_by_mod == 1) {
        reshade::set_config_value(nullptr, "GENERAL", "Disable", 0);
        reshade::set_config_value(nullptr, "renodx-telltale-dev", "HostRuntimeDisabledByMod", 0);
        reshade::log::message(reshade::log::level::info, "telltale: host ReShade runtime re-enabled (an earlier build had disabled it for the output proxy)");
      }

      renodx::mods::shader::force_pipeline_cloning = true;
      renodx::mods::shader::expected_constant_buffer_space = 50;
      renodx::mods::shader::expected_constant_buffer_index = 13;
      renodx::mods::shader::allow_multiple_push_constants = true;

      renodx::mods::swapchain::expected_constant_buffer_index = 13;
      renodx::mods::swapchain::expected_constant_buffer_space = 50;
      renodx::mods::swapchain::use_resource_cloning = true;
      // Dev switch: borderless forcing restyles the window, which in a small windowed test harness makes Present(0, 0) wait for the vblank.
      bool force_borderless = true;
      reshade::get_config_value(nullptr, "renodx-telltale-dev", "ForceBorderless", force_borderless);
      renodx::mods::swapchain::force_borderless = force_borderless;
      renodx::mods::swapchain::SetUseHDR10();
      renodx::mods::swapchain::swap_chain_proxy_shaders = {
          {
              reshade::api::device_api::d3d11,
              {
                  .vertex_shader = __swap_chain_proxy_vertex_shader_dx11,
                  .pixel_shader = __swap_chain_proxy_pixel_shader_dx11,
              },
          },
      };

      // Screen-sized targets only: the aspect ratio check keeps the 32-size 2D LUT and other non-screen textures out. This includes the bloom
      // chain (RGBM 8 bit targets at 1/2 to 1/16 of the screen, as Luma 1 upgraded them). The tolerance is about one pixel on a 1/16 mip at
      // 1080p (120x67 instead of 120x67.5), where the default 0.0001 would leave the smallest mip in 8 bit.
      for (const auto old_format : {
               reshade::api::format::r8g8b8a8_typeless,
               reshade::api::format::r8g8b8a8_unorm,
               reshade::api::format::r8g8b8a8_unorm_srgb,
               reshade::api::format::b8g8r8a8_typeless,
               reshade::api::format::b8g8r8a8_unorm,
               reshade::api::format::b8g8r8a8_unorm_srgb,
               reshade::api::format::b8g8r8x8_typeless,
               reshade::api::format::b8g8r8x8_unorm,
               reshade::api::format::b8g8r8x8_unorm_srgb,
               reshade::api::format::r10g10b10a2_typeless,
               reshade::api::format::r10g10b10a2_unorm,
               reshade::api::format::r11g11b10_float,
           }) {
        // The Walking Dead renders its scene into a 4x MSAA R11G11B10_FLOAT target with depth-equal passes. With that target cloned to
        // RGBA16F every scene draw is lost (the AA resolve reads black) and the format already holds values above 1, so it stays as is.
        if (old_format == reshade::api::format::r11g11b10_float && title == telltale::Title::WALKING_DEAD_DEFINITIVE) continue;
        renodx::mods::swapchain::resource_upgrade_infos.push_back({
            .old_format = old_format,
            .new_format = reshade::api::format::r16g16b16a16_float,
            .use_resource_view_cloning = true,
            .aspect_ratio = static_cast<float>(renodx::mods::swapchain::SwapChainUpgradeTarget::BACK_BUFFER),
            .aspect_ratio_tolerance = 0.015f,
            .usage_include = reshade::api::resource_usage::render_target,
        });
      }

      reshade::register_event<reshade::addon_event::create_swapchain>(OnCreateSwapchain);
      reshade::register_event<reshade::addon_event::init_swapchain>(OnInitSwapchain);
      break;
    }
    case DLL_PROCESS_DETACH:
      reshade::unregister_event<reshade::addon_event::create_swapchain>(OnCreateSwapchain);
      reshade::unregister_event<reshade::addon_event::init_swapchain>(OnInitSwapchain);
      break;
  }

  telltale::UseSettings(fdw_reason);
  telltale::emissive::Use(fdw_reason);
  renodx::mods::swapchain::Use(fdw_reason, &telltale::shader_injection);
  telltale::ui::Use(fdw_reason);
  telltale::motion_vectors::Use(fdw_reason);
  telltale::dlaa::Use(fdw_reason);
  renodx::mods::shader::Use(fdw_reason, custom_shaders, &telltale::shader_injection);
  telltale::patch_constants::Use(fdw_reason, custom_shaders);
  // After the shader mod: its create callback must register later, so replacement hashes come from the unpatched bytecode
  telltale::light_cap::Use(fdw_reason);
  telltale::tonemap_patch::Use(fdw_reason, custom_shaders);

  if (fdw_reason == DLL_PROCESS_DETACH) {
    telltale::dlaa::Configure(fdw_reason);
    reshade::unregister_addon(h_module);
  }

  return TRUE;
}
