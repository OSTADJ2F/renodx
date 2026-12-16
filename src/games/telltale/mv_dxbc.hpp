/*
 * Ported from Luma 1 (https://github.com/Filoppi/Luma-Framework, Filoppi and contributors), game mod
 * "Batman The Telltale Series" (Amir Tarbiyat), file dxbc.h. The container, signature and declaration pieces the motion vector patches need on top
 * of dxbc.hpp (which holds the instruction splitting, the operand walk and the container hash). Behaviour is unchanged.
 */

#pragma once

#include <windows.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <initializer_list>
#include <string>
#include <unordered_map>
#include <vector>

#include <deps/d3d12/include/directx/D3D12TokenizedProgramFormat.hpp>

#include "./dxbc.hpp"

namespace telltale::dxbc {

struct Chunk {
  uint32_t fourcc;
  std::vector<uint8_t> data;
};

inline bool ReadChunks(const uint8_t* code, size_t size, std::vector<Chunk>* chunks) {
  if (size < CHUNK_OFFSETS_OFFSET || std::memcmp(code, "DXBC", 4) != 0) return false;
  uint32_t file_size = 0;
  uint32_t chunk_count = 0;
  std::memcpy(&file_size, code + FILE_SIZE_OFFSET, sizeof(file_size));
  std::memcpy(&chunk_count, code + CHUNK_COUNT_OFFSET, sizeof(chunk_count));
  if (file_size != size || CHUNK_OFFSETS_OFFSET + static_cast<size_t>(chunk_count) * sizeof(uint32_t) > size) return false;
  for (uint32_t i = 0; i < chunk_count; i++) {
    uint32_t chunk_offset = 0;
    std::memcpy(&chunk_offset, code + CHUNK_OFFSETS_OFFSET + static_cast<size_t>(i) * sizeof(uint32_t), sizeof(chunk_offset));
    const size_t offset = chunk_offset;
    if (offset + 8 > size) return false;
    uint32_t fourcc = 0;
    uint32_t chunk_size = 0;
    std::memcpy(&fourcc, code + offset, 4);
    std::memcpy(&chunk_size, code + offset + 4, 4);
    if (offset + 8 + chunk_size > size) return false;
    chunks->push_back({.fourcc = fourcc, .data = std::vector<uint8_t>(code + offset + 8, code + offset + 8 + chunk_size)});
  }
  return true;
}

// The first chunk with the code (or the alternative one: the program is SHEX or SHDR), or null
inline Chunk* FindChunk(std::vector<Chunk>* chunks, uint32_t fourcc, uint32_t alternative = 0) {
  const auto chunk = std::ranges::find_if(*chunks, [&](const Chunk& candidate) { return candidate.fourcc == fourcc || candidate.fourcc == alternative; });
  return (chunk != chunks->end() ? &*chunk : nullptr);
}

// A new container (sizes, offsets, checksum)
inline std::vector<uint8_t> WriteChunks(const std::vector<Chunk>& chunks) {
  const size_t header_size = CHUNK_OFFSETS_OFFSET + chunks.size() * sizeof(uint32_t);
  size_t size = header_size;
  for (const Chunk& chunk : chunks) {
    size += 8 + chunk.data.size();
  }
  std::vector<uint8_t> code(size);
  std::memcpy(code.data(), "DXBC", 4);
  const uint32_t version = 1;
  const uint32_t file_size = static_cast<uint32_t>(size);
  const uint32_t chunk_count = static_cast<uint32_t>(chunks.size());
  std::memcpy(code.data() + VERSION_OFFSET, &version, sizeof(version));
  std::memcpy(code.data() + FILE_SIZE_OFFSET, &file_size, sizeof(file_size));
  std::memcpy(code.data() + CHUNK_COUNT_OFFSET, &chunk_count, sizeof(chunk_count));
  size_t offset = header_size;
  for (size_t i = 0; i < chunks.size(); i++) {
    const uint32_t chunk_offset = static_cast<uint32_t>(offset);
    const uint32_t chunk_size = static_cast<uint32_t>(chunks[i].data.size());
    std::memcpy(code.data() + CHUNK_OFFSETS_OFFSET + i * sizeof(uint32_t), &chunk_offset, sizeof(chunk_offset));
    std::memcpy(code.data() + offset, &chunks[i].fourcc, 4);
    std::memcpy(code.data() + offset + 4, &chunk_size, 4);
    std::memcpy(code.data() + offset + 8, chunks[i].data.data(), chunk_size);
    offset += 8 + chunk_size;
  }
  const auto hash = ComputeContainerHash(code.data(), code.size());
  std::memcpy(code.data() + HASH_OFFSET, hash.data(), HASH_SIZE);
  return code;
}

// The opcodes that declare (before the first body instruction)
inline bool IsDeclaration(D3D10_SB_OPCODE_TYPE opcode) {
  switch (opcode) {
    case D3D10_SB_OPCODE_DCL_RESOURCE:
    case D3D10_SB_OPCODE_DCL_CONSTANT_BUFFER:
    case D3D10_SB_OPCODE_DCL_SAMPLER:
    case D3D10_SB_OPCODE_DCL_INDEX_RANGE:
    case D3D10_SB_OPCODE_DCL_GS_OUTPUT_PRIMITIVE_TOPOLOGY:
    case D3D10_SB_OPCODE_DCL_GS_INPUT_PRIMITIVE:
    case D3D10_SB_OPCODE_DCL_MAX_OUTPUT_VERTEX_COUNT:
    case D3D10_SB_OPCODE_DCL_INPUT:
    case D3D10_SB_OPCODE_DCL_INPUT_SGV:
    case D3D10_SB_OPCODE_DCL_INPUT_SIV:
    case D3D10_SB_OPCODE_DCL_INPUT_PS:
    case D3D10_SB_OPCODE_DCL_INPUT_PS_SGV:
    case D3D10_SB_OPCODE_DCL_INPUT_PS_SIV:
    case D3D10_SB_OPCODE_DCL_OUTPUT:
    case D3D10_SB_OPCODE_DCL_OUTPUT_SGV:
    case D3D10_SB_OPCODE_DCL_OUTPUT_SIV:
    case D3D10_SB_OPCODE_DCL_TEMPS:
    case D3D10_SB_OPCODE_DCL_INDEXABLE_TEMP:
    case D3D10_SB_OPCODE_DCL_GLOBAL_FLAGS:
    case D3D11_SB_OPCODE_DCL_STREAM:
    case D3D11_SB_OPCODE_DCL_FUNCTION_BODY:
    case D3D11_SB_OPCODE_DCL_FUNCTION_TABLE:
    case D3D11_SB_OPCODE_DCL_INTERFACE:
    case D3D11_SB_OPCODE_DCL_INPUT_CONTROL_POINT_COUNT:
    case D3D11_SB_OPCODE_DCL_OUTPUT_CONTROL_POINT_COUNT:
    case D3D11_SB_OPCODE_DCL_TESS_DOMAIN:
    case D3D11_SB_OPCODE_DCL_TESS_PARTITIONING:
    case D3D11_SB_OPCODE_DCL_TESS_OUTPUT_PRIMITIVE:
    case D3D11_SB_OPCODE_DCL_HS_MAX_TESSFACTOR:
    case D3D11_SB_OPCODE_DCL_HS_FORK_PHASE_INSTANCE_COUNT:
    case D3D11_SB_OPCODE_DCL_HS_JOIN_PHASE_INSTANCE_COUNT:
    case D3D11_SB_OPCODE_DCL_THREAD_GROUP:
    case D3D11_SB_OPCODE_DCL_UNORDERED_ACCESS_VIEW_TYPED:
    case D3D11_SB_OPCODE_DCL_UNORDERED_ACCESS_VIEW_RAW:
    case D3D11_SB_OPCODE_DCL_UNORDERED_ACCESS_VIEW_STRUCTURED:
    case D3D11_SB_OPCODE_DCL_THREAD_GROUP_SHARED_MEMORY_RAW:
    case D3D11_SB_OPCODE_DCL_THREAD_GROUP_SHARED_MEMORY_STRUCTURED:
    case D3D11_SB_OPCODE_DCL_RESOURCE_RAW:
    case D3D11_SB_OPCODE_DCL_RESOURCE_STRUCTURED:
    case D3D11_SB_OPCODE_DCL_GS_INSTANCE_COUNT:
      return true;
    default:
      return false;
  }
}

// An ISGN/OSGN element (24 bytes each, names after them)
struct SignatureElement {
  std::string name;
  uint32_t semantic_index;
  uint32_t system_value;
  uint32_t component_type;
  uint32_t reg;
  uint8_t mask;
  uint8_t rw_mask;  // Components used (inputs) or never written (outputs)
};

inline bool ReadSignature(const std::vector<uint8_t>& data, std::vector<SignatureElement>* elements) {
  if (data.size() < 8)
    return false;
  uint32_t count, first;
  std::memcpy(&count, data.data(), 4);
  std::memcpy(&first, data.data() + 4, 4);
  if (first != 8 || 8 + size_t(count) * 24 > data.size())
    return false;
  for (uint32_t i = 0; i < count; i++) {
    const uint8_t* entry = data.data() + 8 + i * 24;
    uint32_t values[5];
    std::memcpy(values, entry, sizeof(values));
    const auto name_end = std::find(data.begin() + std::min<size_t>(values[0], data.size()), data.end(), uint8_t(0));
    if (values[0] >= data.size() || name_end == data.end())
      return false;
    elements->push_back({.name = std::string(data.begin() + values[0], name_end), .semantic_index = values[1], .system_value = values[2], .component_type = values[3], .reg = values[4], .mask = entry[20], .rw_mask = entry[21]});
  }
  return true;
}

inline std::vector<uint8_t> WriteSignature(const std::vector<SignatureElement>& elements) {
  std::vector<uint8_t> data(8 + elements.size() * 24);
  const uint32_t header[2] = {uint32_t(elements.size()), 8};
  std::memcpy(data.data(), header, sizeof(header));
  std::unordered_map<std::string, uint32_t> name_offsets;
  for (size_t i = 0; i < elements.size(); i++) {
    const SignatureElement& element = elements[i];
    auto [name, added] = name_offsets.try_emplace(element.name, uint32_t(data.size()));
    if (added) {
      data.insert(data.end(), element.name.c_str(), element.name.c_str() + element.name.size() + 1);
    }
    const uint32_t values[5] = {name->second, element.semantic_index, element.system_value, element.component_type, element.reg};
    std::memcpy(data.data() + 8 + i * 24, values, sizeof(values));
    data[8 + i * 24 + 20] = element.mask;
    data[8 + i * 24 + 21] = element.rw_mask;
  }
  data.resize((data.size() + 3) & ~size_t(3), 0xAB);  // fxc pads the names with 0xAB
  return data;
}

// Calls "visit" on every operand of a body instruction. False if its operands don't exactly fill it.
template <typename Visit>
bool WalkOperands(const std::vector<uint32_t>& tokens, const Instruction& instruction, Visit&& visit) {
  const size_t end = instruction.begin + instruction.length;
  size_t i = instruction.begin + 1;
  // Extended opcode tokens (sample offsets, resource dimension/return type)
  for (uint32_t extended = tokens[instruction.begin]; DECODE_IS_D3D10_SB_OPCODE_EXTENDED(extended); extended = tokens[i++]) {
    if (i >= end)
      return false;
  }
  while (i < end) {
    i = WalkOperand(tokens, i, end, visit);
    if (i == 0)
      return false;
  }
  return i == end;
}

// Operand tokens for the instructions added here
constexpr uint32_t RegisterOperand(D3D10_SB_OPERAND_TYPE type) {
  return ENCODE_D3D10_SB_OPERAND_NUM_COMPONENTS(D3D10_SB_OPERAND_4_COMPONENT) | ENCODE_D3D10_SB_OPERAND_TYPE(type) | ENCODE_D3D10_SB_OPERAND_INDEX_DIMENSION(D3D10_SB_OPERAND_INDEX_1D) | ENCODE_D3D10_SB_OPERAND_INDEX_REPRESENTATION(0, D3D10_SB_OPERAND_INDEX_IMMEDIATE32);
}
constexpr uint32_t Destination(D3D10_SB_OPERAND_TYPE type, uint32_t mask) {
  return RegisterOperand(type) | ENCODE_D3D10_SB_OPERAND_4_COMPONENT_SELECTION_MODE(D3D10_SB_OPERAND_4_COMPONENT_MASK_MODE) | ENCODE_D3D10_SB_OPERAND_4_COMPONENT_MASK(mask);
}
constexpr uint32_t Source(D3D10_SB_OPERAND_TYPE type, uint32_t x, uint32_t y, uint32_t z, uint32_t w) {
  return RegisterOperand(type) | ENCODE_D3D10_SB_OPERAND_4_COMPONENT_SELECTION_MODE(D3D10_SB_OPERAND_4_COMPONENT_SWIZZLE_MODE) | ENCODE_D3D10_SB_OPERAND_4_COMPONENT_SWIZZLE(x, y, z, w);
}
constexpr uint32_t MASK_XY = D3D10_SB_OPERAND_4_COMPONENT_MASK_X | D3D10_SB_OPERAND_4_COMPONENT_MASK_Y;
constexpr uint32_t MASK_XYW = MASK_XY | D3D10_SB_OPERAND_4_COMPONENT_MASK_W;

// Copies the version, length and declaration tokens with "added_temps" more temps ("first_temp" gets the first; a temps
// declaration is appended if none), inserting "after(index)"'s tokens after each declaration so new ones join their group, as
// fxc orders them.
template <typename After>
std::vector<uint32_t> CopyDeclarations(const std::vector<uint32_t>& tokens, const std::vector<Instruction>& instructions, size_t first_body, uint32_t added_temps, uint32_t* first_temp, After&& after) {
  std::vector<uint32_t> declarations(tokens.begin(), tokens.begin() + 2);
  bool has_temps = false;
  *first_temp = 0;
  for (size_t i = 0; i < first_body; i++) {
    const Instruction& instruction = instructions[i];
    const size_t position = declarations.size();
    declarations.insert(declarations.end(), tokens.begin() + instruction.begin, tokens.begin() + instruction.begin + instruction.length);
    if (instruction.opcode == D3D10_SB_OPCODE_DCL_TEMPS) {
      *first_temp = declarations[position + 1];
      declarations[position + 1] += added_temps;
      has_temps = true;
    }
    const std::vector<uint32_t> added = after(i);
    declarations.insert(declarations.end(), added.begin(), added.end());
  }
  if (!has_temps) {
    declarations.insert(declarations.end(), {ENCODE_D3D10_SB_OPCODE_TYPE(D3D10_SB_OPCODE_DCL_TEMPS) | ENCODE_D3D10_SB_TOKENIZED_INSTRUCTION_LENGTH(2), added_temps});
  }
  return declarations;
}

// Index of the last declaration with one of the opcodes, or "first_body" if none
inline size_t FindLastDeclaration(const std::vector<Instruction>& instructions, size_t first_body, std::initializer_list<D3D10_SB_OPCODE_TYPE> opcodes) {
  size_t last = first_body;
  for (size_t i = 0; i < first_body; i++) {
    if (std::ranges::find(opcodes, instructions[i].opcode) != opcodes.end()) {
      last = i;
    }
  }
  return last;
}

// The program's tokens, split into instructions, and the index of the first one past the declarations; false on a broken length
inline bool ReadProgram(const Chunk& program, std::vector<uint32_t>* tokens, std::vector<Instruction>* instructions, size_t* first_body) {
  if (program.data.size() % 4 != 0)
    return false;
  tokens->resize(program.data.size() / 4);
  std::memcpy(tokens->data(), program.data.data(), program.data.size());
  if (!SplitInstructions(*tokens, instructions))
    return false;
  *first_body = size_t(std::ranges::find_if(*instructions, [](const Instruction& instruction) { return instruction.opcode != D3D10_SB_OPCODE_CUSTOMDATA && !IsDeclaration(instruction.opcode); }) - instructions->begin());
  return true;
}

// The patched tokens as the program, with their length token set
inline void WriteProgram(std::vector<uint32_t>* tokens, Chunk* program) {
  (*tokens)[1] = uint32_t(tokens->size());
  program->data.resize(tokens->size() * 4);
  std::memcpy(program->data.data(), tokens->data(), program->data.size());
}

}  // namespace telltale::dxbc
