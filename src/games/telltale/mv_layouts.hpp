/*
 * Ported from Luma 1 (https://github.com/Filoppi/Luma-Framework, Filoppi and contributors), game mod
 * "Batman The Telltale Series" (Amir Tarbiyat), file motion_vector_patch.h (namespace Batman) and the hashes of main.cpp.
 */

#pragma once

#include <cstdint>
#include <span>
#include <utility>

#include "./mv_patch.hpp"
#include "./title.hpp"

// The per title table of the motion vector system (motion_vectors.hpp). The system itself is title agnostic: a title without an entry
// here keeps the system inactive. Walking Dead has no entry until its own vertex shader survey (plan phase 9): its game motion vectors
// are never used.
namespace telltale::mv_layouts {

struct TitleLayout {
  // The slots, registers and inputs the vertex and pixel shader patches use
  mv_patch::Layout patch;
  // The pixel shader that ends the scene: draws from it on are not scene draws (Batman: the bloom prefilter)
  uint32_t scene_end_pixel_hash;
  // The compute shader that skins characters (t1 source vertices, u0 skinned vertices), whose previous output is kept; 0 for none
  uint32_t skinning_compute_hash;
};

// Batman (native D3D11, SM5). The previous frame's per-draw constants are the second run's copies at cb10-cb13 (cb0-cb3 are the
// current ones), its resources are read from the same registers, and the second run reads a previous copy of the position input:
// TEXCOORD7 if the shader reads it (compute skinned characters), else POSITION.
// Register scan of the Luma 1 dump (96 VS, 481 PS): VS outputs o0-o7, VS inputs v0-v6, PS inputs v0-v8, PS targets o0-o3. The position
// registers are past all of them (9 and 10) and the target is past the targets (o4). The VS constant buffers are cb0-cb5, so the jitter
// (cb9) and the previous copies (cb10-cb13) are free.
inline constexpr std::pair<uint32_t, uint32_t> BATMAN_PREVIOUS_SLOTS[] = {{0, 10}, {1, 11}, {2, 12}, {3, 13}};
inline constexpr mv_patch::InputSemantic BATMAN_PREVIOUS_POSITION_CANDIDATES[] = {{"TEXCOORD", 7}, {"POSITION", 0}};

inline constexpr TitleLayout BATMAN = {
    .patch =
        {
            .object_slot = 0,
            .previous_slots = BATMAN_PREVIOUS_SLOTS,
            .jitter_slot = 9,
            .current_position_register = 9,
            .previous_position_register = 10,
            .target_slot = 4,
            .view_projection_row = mv_patch::Layout::NO_ROW,
            .remap_resources = false,
            .previous_position_input = true,
            .previous_position_candidates = BATMAN_PREVIOUS_POSITION_CANDIDATES,
        },
    .scene_end_pixel_hash = 0x82CC606Au,
    .skinning_compute_hash = 0xCA3E1CA3u,
};

// nullptr: the title has no finished table, the system stays inactive
inline const TitleLayout* FindLayout(Title title) {
  switch (title) {
    case Title::BATMAN_S1:
    case Title::BATMAN_S2:
      return &BATMAN;
    case Title::WALKING_DEAD_DEFINITIVE:
    case Title::UNKNOWN:
      break;
  }
  return nullptr;
}

}  // namespace telltale::mv_layouts
