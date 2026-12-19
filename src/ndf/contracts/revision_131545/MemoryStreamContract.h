#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

namespace wrg::ndf::revision_131545 {

inline constexpr std::size_t MemoryStreamBytes = 88;
inline constexpr uintptr_t MemoryStreamAllocate = 0x004FC480u;
inline constexpr std::array<uint8_t, 6> MemoryStreamAllocatePrologue{0x56,0xE8,0x3A,0x4E,0x01,0x00};
inline constexpr uintptr_t MemoryStreamConstruct = 0x004F7470u;
inline constexpr std::array<uint8_t, 6> MemoryStreamConstructPrologue{0x55,0x8B,0xEC,0x6A,0xFF,0x68};
inline constexpr uintptr_t MemoryStreamVtable = 0x01928084u;
inline constexpr uintptr_t MemoryStreamWrite = 0x0051DEE0u;
inline constexpr std::array<uint8_t, 6> MemoryStreamWritePrologue{0x56,0x57,0x8B,0x7C,0x24,0x10};
inline constexpr uintptr_t MemoryStreamSeek = 0x00518ED0u;
inline constexpr std::array<uint8_t, 6> MemoryStreamSeekPrologue{0x8B,0x44,0x24,0x04,0x89,0x41};
inline constexpr uintptr_t MemoryStreamRelease = 0x004E6690u;
inline constexpr std::array<uint8_t, 6> MemoryStreamReleasePrologue{0x8B,0x4C,0x24,0x08,0x8A,0x01};
inline constexpr std::size_t MemoryStreamReferenceOffset = 16;

}
