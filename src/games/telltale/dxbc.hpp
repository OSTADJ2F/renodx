/*
 * Ported from Luma 1 (https://github.com/Filoppi/Luma-Framework, Filoppi and contributors), game mod
 * "Batman The Telltale Series" (Amir Tarbiyat), file dxbc.h, and Luma Core's Shader::CalcDXBCHash and
 * Hash::MD5 (hash.h), which come from "dxbc-spirv" by Philip Rebohle (MIT license).
 * Only the pieces the light cap patch needs are ported: instruction splitting, operand walking, finding the
 * program chunk and recomputing the container hash. Behaviour is unchanged.
 */

#pragma once

#include <windows.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <optional>
#include <vector>

#include <deps/d3d12/include/directx/D3D12TokenizedProgramFormat.hpp>

namespace telltale::dxbc {

// DXBC container layout: "DXBC", 16 byte hash, version, file size, chunk count, then one offset per chunk
constexpr size_t HASH_OFFSET = 4;
constexpr size_t HASH_SIZE = 16;
constexpr size_t VERSION_OFFSET = 20;
constexpr size_t FILE_SIZE_OFFSET = 24;
constexpr size_t CHUNK_COUNT_OFFSET = 28;
constexpr size_t CHUNK_OFFSETS_OFFSET = 32;

constexpr uint32_t FourCC(const char (&name)[5]) {
  return static_cast<uint32_t>(static_cast<uint8_t>(name[0])) | (static_cast<uint32_t>(static_cast<uint8_t>(name[1])) << 8)
         | (static_cast<uint32_t>(static_cast<uint8_t>(name[2])) << 16) | (static_cast<uint32_t>(static_cast<uint8_t>(name[3])) << 24);
}

struct Instruction {
  size_t begin;
  size_t length;
  D3D10_SB_OPCODE_TYPE opcode;
};

struct ProgramChunk {
  size_t offset;  // Of the chunk data (its version and length tokens first) inside the container
  size_t size;
};

namespace internal {

struct Md5Hasher {
  static constexpr size_t BLOCK_SIZE = 64u;

  std::array<uint8_t, BLOCK_SIZE> block = {};
  uint64_t size = 0u;
  std::array<uint32_t, 4u> state = {0x67452301u, 0xefcdab89u, 0x98badcfeu, 0x10325476u};

  void Update(const void* data, size_t length) {
    const auto* source = static_cast<const uint8_t*>(data);

    // An incomplete block is filled first
    const size_t block_offset = size % BLOCK_SIZE;
    size += length;

    if (block_offset != 0u) {
      const size_t filled = std::min(length, BLOCK_SIZE - block_offset);
      std::memcpy(&block[block_offset], source, filled);

      length -= filled;
      source += filled;

      if (block_offset + filled >= BLOCK_SIZE) {
        ProcessBlock(block.data());
      }
    }

    while (length >= BLOCK_SIZE) {
      ProcessBlock(source);

      source += BLOCK_SIZE;
      length -= BLOCK_SIZE;
    }

    if (length != 0u) {
      std::memcpy(block.data(), source, length);
    }
  }

  // The current state as the digest, without finalizing the stream (what DXBC hashing wants)
  std::array<uint8_t, HASH_SIZE> GetDigest() const {
    std::array<uint8_t, HASH_SIZE> digest = {};
    for (uint32_t i = 0u; i < state.size(); i++) {
      for (uint32_t j = 0u; j < sizeof(uint32_t); j++) {
        digest[sizeof(uint32_t) * i + j] = static_cast<uint8_t>((state[i] >> (8u * j)) & 0xFFu);
      }
    }
    return digest;
  }

  void ProcessBlock(const uint8_t* data) {
    static constexpr std::array<uint8_t, 64u> SHIFTS = {
        7u, 12u, 17u, 22u, 7u, 12u, 17u, 22u, 7u, 12u, 17u, 22u, 7u, 12u, 17u, 22u,
        5u, 9u,  14u, 20u, 5u, 9u,  14u, 20u, 5u, 9u,  14u, 20u, 5u, 9u,  14u, 20u,
        4u, 11u, 16u, 23u, 4u, 11u, 16u, 23u, 4u, 11u, 16u, 23u, 4u, 11u, 16u, 23u,
        6u, 10u, 15u, 21u, 6u, 10u, 15u, 21u, 6u, 10u, 15u, 21u, 6u, 10u, 15u, 21u,
    };

    static constexpr std::array<uint32_t, 64u> CONSTANTS = {
        0xd76aa478u, 0xe8c7b756u, 0x242070dbu, 0xc1bdceeeu,
        0xf57c0fafu, 0x4787c62au, 0xa8304613u, 0xfd469501u,
        0x698098d8u, 0x8b44f7afu, 0xffff5bb1u, 0x895cd7beu,
        0x6b901122u, 0xfd987193u, 0xa679438eu, 0x49b40821u,
        0xf61e2562u, 0xc040b340u, 0x265e5a51u, 0xe9b6c7aau,
        0xd62f105du, 0x02441453u, 0xd8a1e681u, 0xe7d3fbc8u,
        0x21e1cde6u, 0xc33707d6u, 0xf4d50d87u, 0x455a14edu,
        0xa9e3e905u, 0xfcefa3f8u, 0x676f02d9u, 0x8d2a4c8au,
        0xfffa3942u, 0x8771f681u, 0x6d9d6122u, 0xfde5380cu,
        0xa4beea44u, 0x4bdecfa9u, 0xf6bb4b60u, 0xbebfbc70u,
        0x289b7ec6u, 0xeaa127fau, 0xd4ef3085u, 0x04881d05u,
        0xd9d4d039u, 0xe6db99e5u, 0x1fa27cf8u, 0xc4ac5665u,
        0xf4292244u, 0x432aff97u, 0xab9423a7u, 0xfc93a039u,
        0x655b59c3u, 0x8f0ccc92u, 0xffeff47du, 0x85845dd1u,
        0x6fa87e4fu, 0xfe2ce6e0u, 0xa3014314u, 0x4e0811a1u,
        0xf7537e82u, 0xbd3af235u, 0x2ad7d2bbu, 0xeb86d391u,
    };

    std::array<uint32_t, 16u> words = {};
    for (uint32_t i = 0u; i < words.size(); i++) {
      std::memcpy(&words[i], &data[4u * i], sizeof(uint32_t));  // Little endian
    }

    uint32_t a = state[0u];
    uint32_t b = state[1u];
    uint32_t c = state[2u];
    uint32_t d = state[3u];

    // One MD5 step: the state rotates, "f" is the round's mixing of b, c, d
    const auto step = [&](uint32_t i, uint32_t f, uint32_t g) {
      f = f + a + CONSTANTS[i] + words[g];
      a = d;
      d = c;
      c = b;
      b += (f << SHIFTS[i]) + (f >> (32u - SHIFTS[i]));
    };

    for (uint32_t i = 0u; i < 16u; i++) {
      step(i, (b & c) | (~b & d), i);
    }
    for (uint32_t i = 16u; i < 32u; i++) {
      step(i, (d & b) | (~d & c), (5u * i + 1u) % 16u);
    }
    for (uint32_t i = 32u; i < 48u; i++) {
      step(i, b ^ c ^ d, (3u * i + 5u) % 16u);
    }
    for (uint32_t i = 48u; i < 64u; i++) {
      step(i, c ^ (b | ~d), (7u * i) % 16u);
    }

    state[0u] += a;
    state[1u] += b;
    state[2u] += c;
    state[3u] += d;
  }
};

}  // namespace internal

// The container's hash: MD5 of everything after the hash field, with DXBC's own padding (the last block is not finalized
// properly, the padding depends on the size of the stream). Zeroes if the container is shorter than its header.
inline std::array<uint8_t, HASH_SIZE> ComputeContainerHash(const uint8_t* container, size_t size) {
  constexpr size_t BLOCK_SIZE = internal::Md5Hasher::BLOCK_SIZE;

  if (size < VERSION_OFFSET) return {};

  const uint8_t* bytes = container + VERSION_OFFSET;
  size -= VERSION_OFFSET;

  // Byte representations of the bit count and of a number derived from it, both appended to the stream
  const uint32_t bit_count = static_cast<uint32_t>(size) * 8u;
  const uint32_t derived_count = (bit_count >> 2u) | 1u;

  std::array<uint8_t, sizeof(uint32_t)> bit_count_bytes = {};
  std::array<uint8_t, sizeof(uint32_t)> derived_count_bytes = {};
  for (uint32_t i = 0u; i < sizeof(uint32_t); i++) {
    bit_count_bytes[i] = static_cast<uint8_t>((bit_count >> (8u * i)) & 0xFFu);
    derived_count_bytes[i] = static_cast<uint8_t>((derived_count >> (8u * i)) & 0xFFu);
  }

  const size_t remainder = size % BLOCK_SIZE;
  const size_t padding_size = BLOCK_SIZE - remainder;

  internal::Md5Hasher hasher = {};
  hasher.Update(bytes, size - remainder);

  static constexpr std::array<uint8_t, BLOCK_SIZE> PADDING = {0x80u};

  if (remainder >= 56u) {
    // The last block is padded to 64 bytes, then a null block with the custom finalizer follows
    hasher.Update(&bytes[size - remainder], remainder);
    hasher.Update(PADDING.data(), padding_size);

    hasher.Update(bit_count_bytes.data(), bit_count_bytes.size());
    hasher.Update(PADDING.data() + bit_count_bytes.size(), PADDING.size() - bit_count_bytes.size() - derived_count_bytes.size());
    hasher.Update(derived_count_bytes.data(), derived_count_bytes.size());
  } else {
    hasher.Update(bit_count_bytes.data(), bit_count_bytes.size());

    if (remainder != 0u) {
      hasher.Update(&bytes[size - remainder], remainder);
    }

    hasher.Update(PADDING.data(), padding_size - bit_count_bytes.size() - derived_count_bytes.size());
    hasher.Update(derived_count_bytes.data(), derived_count_bytes.size());
  }

  return hasher.GetDigest();
}

// The first SHEX/SHDR chunk of a container, or nothing if the container (header, chunk offsets and sizes) is not valid
inline std::optional<ProgramChunk> FindProgramChunk(const uint8_t* container, size_t size) {
  if (size < CHUNK_OFFSETS_OFFSET || std::memcmp(container, "DXBC", 4) != 0) return std::nullopt;

  uint32_t file_size = 0u;
  uint32_t chunk_count = 0u;
  std::memcpy(&file_size, container + FILE_SIZE_OFFSET, sizeof(file_size));
  std::memcpy(&chunk_count, container + CHUNK_COUNT_OFFSET, sizeof(chunk_count));
  if (file_size != size || CHUNK_OFFSETS_OFFSET + static_cast<size_t>(chunk_count) * sizeof(uint32_t) > size) return std::nullopt;

  constexpr uint32_t SHEX = FourCC("SHEX");
  constexpr uint32_t SHDR = FourCC("SHDR");

  std::optional<ProgramChunk> program;
  for (uint32_t i = 0u; i < chunk_count; i++) {
    uint32_t chunk_offset = 0u;
    std::memcpy(&chunk_offset, container + CHUNK_OFFSETS_OFFSET + static_cast<size_t>(i) * sizeof(uint32_t), sizeof(chunk_offset));
    const size_t offset = chunk_offset;
    if (offset + 8 > size) return std::nullopt;

    uint32_t fourcc = 0u;
    uint32_t chunk_size = 0u;
    std::memcpy(&fourcc, container + offset, sizeof(fourcc));
    std::memcpy(&chunk_size, container + offset + 4, sizeof(chunk_size));
    if (offset + 8 + chunk_size > size) return std::nullopt;

    if (!program.has_value() && (fourcc == SHEX || fourcc == SHDR)) {
      program = ProgramChunk{.offset = offset + 8, .size = chunk_size};
    }
  }
  return program;
}

// Splits the SHEX/SHDR tokens after the version and length into instructions (length from the opcode token, or the second token
// for custom data). False if the lengths don't add up.
inline bool SplitInstructions(const std::vector<uint32_t>& tokens, std::vector<Instruction>* instructions) {
  if (tokens.size() < 2 || tokens[1] != tokens.size()) return false;

  size_t i = 2;
  while (i < tokens.size()) {
    const D3D10_SB_OPCODE_TYPE opcode = DECODE_D3D10_SB_OPCODE_TYPE(tokens[i]);
    const size_t length = (opcode == D3D10_SB_OPCODE_CUSTOMDATA
                               ? ((i + 1 < tokens.size()) ? tokens[i + 1] : 0)
                               : DECODE_D3D10_SB_TOKENIZED_INSTRUCTION_LENGTH(tokens[i]));
    if (length == 0 || i + length > tokens.size()) return false;
    instructions->push_back({.begin = i, .length = length, .opcode = opcode});
    i += length;
  }
  return true;
}

// WalkOperand's "first_index_position" when the first index has no immediate part (or the operand no index)
constexpr size_t NO_INDEX = SIZE_MAX;

// Calls "visit(operand_token_position, first_index_position)" on the operand at "i" and on its relative index operands (which
// follow it). Returns the position after the operand, or 0 for unhandled encodings (64 bit immediates and indices).
template <typename Visit>
size_t WalkOperand(const std::vector<uint32_t>& tokens, size_t i, size_t end, Visit&& visit) {
  if (i >= end) return 0;

  const size_t token_position = i;
  const uint32_t token = tokens[i++];
  // Extended operand tokens (modifiers, min precision) chain via their top bit
  for (uint32_t extended = token; DECODE_IS_D3D10_SB_OPERAND_EXTENDED(extended); extended = tokens[i++]) {
    if (i >= end) return 0;
  }

  const D3D10_SB_OPERAND_TYPE type = DECODE_D3D10_SB_OPERAND_TYPE(token);
  if (type == D3D10_SB_OPERAND_TYPE_IMMEDIATE64) return 0;
  if (type == D3D10_SB_OPERAND_TYPE_IMMEDIATE32) {
    i += (DECODE_D3D10_SB_OPERAND_NUM_COMPONENTS(token) == D3D10_SB_OPERAND_4_COMPONENT ? 4 : 1);
    return (i <= end ? i : 0);
  }

  size_t first_index_position = NO_INDEX;
  const uint32_t dimensions = DECODE_D3D10_SB_OPERAND_INDEX_DIMENSION(token);
  for (uint32_t dimension = 0; dimension < dimensions; dimension++) {
    const D3D10_SB_OPERAND_INDEX_REPRESENTATION representation = DECODE_D3D10_SB_OPERAND_INDEX_REPRESENTATION(dimension, token);
    if (representation == D3D10_SB_OPERAND_INDEX_IMMEDIATE32 || representation == D3D10_SB_OPERAND_INDEX_IMMEDIATE32_PLUS_RELATIVE) {
      if (dimension == 0) {
        first_index_position = i;
      }
      i++;
    }
    if (representation == D3D10_SB_OPERAND_INDEX_RELATIVE || representation == D3D10_SB_OPERAND_INDEX_IMMEDIATE32_PLUS_RELATIVE) {
      i = WalkOperand(tokens, i, end, visit);
      if (i == 0) return 0;
    } else if (representation != D3D10_SB_OPERAND_INDEX_IMMEDIATE32) {
      return 0;
    }
    if (i > end) return 0;
  }

  if (!visit(token_position, first_index_position)) return 0;
  return i;
}

}  // namespace telltale::dxbc
