/*
 * Ported from Luma 1 (https://github.com/Filoppi/Luma-Framework, Filoppi and contributors), game mod
 * "Batman The Telltale Series" (Amir Tarbiyat), file light_cap_patch.h (BatmanLightCap::Lift). The edit itself is
 * unchanged; the container handling around it is new (Luma's core spliced the patched program into a copy of the container).
 */

#pragma once

#include <algorithm>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <vector>

#include "./dxbc.hpp"

// The game clamps every lit material to 4.0 with "min o0.xyz, rN, l(4.0, 4.0, 4.0, 0.0)" at the end of its pixel shaders, which
// flattens bright lights in HDR. "Lift" rewrites that clamp to CAP in the shader's bytecode when the game creates the shader (no
// per-frame cost). CAP is the largest finite half float: the scene targets are R16G16B16A16_FLOAT, so the clamp no longer limits
// anything, it only keeps out-of-range values from becoming infinity there. Highlights are compressed to the display peak by the
// display composition alone.
namespace telltale::light_cap {

constexpr float VANILLA_CAP = 4.f;
constexpr float CAP = 65504.f;

// Rewrites the matching "min" clamps in the SHEX/SHDR program tokens ("program", "size" bytes) in place. Returns the number of edits
// (0 leaves "program" untouched). "program" is the SHEX/SHDR chunk data INCLUDING its version and length tokens (what
// "dxbc::SplitInstructions" takes: tokens[1] == size in tokens). Stateless, so it is safe to call from any thread.
inline uint32_t Lift(uint8_t* program, size_t size) {
  if (size % sizeof(uint32_t) != 0 || size < 8) return 0;

  std::vector<uint32_t> tokens(size / sizeof(uint32_t));
  std::memcpy(tokens.data(), program, size);
  std::vector<dxbc::Instruction> instructions;
  if (!dxbc::SplitInstructions(tokens, &instructions)) return 0;

  constexpr uint32_t VANILLA_CAP_BITS[4] = {
      std::bit_cast<uint32_t>(VANILLA_CAP), std::bit_cast<uint32_t>(VANILLA_CAP), std::bit_cast<uint32_t>(VANILLA_CAP), 0u};
  constexpr uint32_t CAP_BITS = std::bit_cast<uint32_t>(CAP);
  constexpr uint32_t COLOR_MASK =
      D3D10_SB_OPERAND_4_COMPONENT_MASK_X | D3D10_SB_OPERAND_4_COMPONENT_MASK_Y | D3D10_SB_OPERAND_4_COMPONENT_MASK_Z;

  uint32_t edits = 0;
  for (const dxbc::Instruction& instruction : instructions) {
    if (instruction.opcode != D3D10_SB_OPCODE_MIN || DECODE_IS_D3D10_SB_OPCODE_EXTENDED(tokens[instruction.begin])) continue;
    const size_t end = instruction.begin + instruction.length;

    // The operands (destination, then two sources) are walked one by one. "dxbc::WalkOperands" can't be used here: it doesn't visit
    // IMMEDIATE32 operands, so the immediate clamp would never be seen.
    size_t positions[3] = {0, 0, 0};
    size_t i = instruction.begin + 1;
    bool walked = true;
    for (size_t k = 0; k < 3 && walked; k++) {
      positions[k] = i;
      i = dxbc::WalkOperand(tokens, i, end, [](size_t, size_t) { return true; });
      walked = (i != 0);
    }
    if (!walked || i != end) continue;

    // Destination: o0 with write mask xyz
    const uint32_t destination = tokens[positions[0]];
    if (DECODE_IS_D3D10_SB_OPERAND_EXTENDED(destination) || DECODE_D3D10_SB_OPERAND_TYPE(destination) != D3D10_SB_OPERAND_TYPE_OUTPUT) continue;
    if (DECODE_D3D10_SB_OPERAND_NUM_COMPONENTS(destination) != D3D10_SB_OPERAND_4_COMPONENT
        || DECODE_D3D10_SB_OPERAND_INDEX_DIMENSION(destination) != D3D10_SB_OPERAND_INDEX_1D
        || DECODE_D3D10_SB_OPERAND_INDEX_REPRESENTATION(0, destination) != D3D10_SB_OPERAND_INDEX_IMMEDIATE32
        || tokens[positions[0] + 1] != 0) {
      continue;
    }
    if (DECODE_D3D10_SB_OPERAND_4_COMPONENT_SELECTION_MODE(destination) != D3D10_SB_OPERAND_4_COMPONENT_MASK_MODE
        || DECODE_D3D10_SB_OPERAND_4_COMPONENT_MASK(destination) != COLOR_MASK) {
      continue;
    }

    // One source is the 4-component immediate (4.0, 4.0, 4.0, 0.0), bit exact. An IMMEDIATE32 operand ends with its 4 values.
    for (size_t source = 1; source <= 2; source++) {
      const size_t position = positions[source];
      const size_t operand_end = (source == 1 ? positions[2] : end);
      const uint32_t token = tokens[position];
      if (DECODE_D3D10_SB_OPERAND_TYPE(token) != D3D10_SB_OPERAND_TYPE_IMMEDIATE32
          || DECODE_D3D10_SB_OPERAND_NUM_COMPONENTS(token) != D3D10_SB_OPERAND_4_COMPONENT) {
        continue;
      }
      const size_t values = operand_end - 4;
      if (std::equal(VANILLA_CAP_BITS, VANILLA_CAP_BITS + 4, tokens.begin() + values)) {
        tokens[values] = CAP_BITS;
        tokens[values + 1] = CAP_BITS;
        tokens[values + 2] = CAP_BITS;
        edits++;
        break;
      }
    }
  }

  if (edits != 0) {
    std::memcpy(program, tokens.data(), size);
  }
  return edits;
}

// Whether three 4.0f words in a row are anywhere in the container: the cheap reject, since most shaders have no clamp to lift.
// Program tokens sit on 4 byte boundaries of the container, so a word scan from its start cannot miss a clamp "Lift" would edit.
inline bool HasCapCandidate(const uint8_t* container, size_t size) {
  constexpr uint32_t VANILLA_CAP_BITS = std::bit_cast<uint32_t>(VANILLA_CAP);

  const size_t word_count = size / sizeof(uint32_t);
  uint32_t run = 0;
  for (size_t i = 0; i < word_count; i++) {
    uint32_t word = 0;
    std::memcpy(&word, container + i * sizeof(uint32_t), sizeof(word));
    if (word == VANILLA_CAP_BITS) {
      if (++run == 3) return true;
    } else {
      run = 0;
    }
  }
  return false;
}

// Lifts the clamps of a whole DXBC container's program in place and recomputes the container hash (D3D refuses a container whose
// hash does not match). Returns the number of edits; 0 leaves the container untouched.
inline uint32_t PatchContainer(uint8_t* container, size_t size) {
  if (size < sizeof(uint32_t) * 3 || !HasCapCandidate(container, size)) return 0;

  const auto program = dxbc::FindProgramChunk(container, size);
  if (!program.has_value()) return 0;

  const uint32_t edits = Lift(container + program->offset, program->size);
  if (edits != 0) {
    const auto hash = dxbc::ComputeContainerHash(container, size);
    std::memcpy(container + dxbc::HASH_OFFSET, hash.data(), hash.size());
  }
  return edits;
}

}  // namespace telltale::light_cap
