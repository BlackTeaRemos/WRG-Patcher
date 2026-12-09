#pragma once

#include <array>
#include <cstdint>

namespace wrg::ndf::revision_131545 {

inline constexpr uintptr_t ImageBase = 0x00400000u;

inline constexpr uintptr_t LoadAddress = 0x0068A7F0u;
inline constexpr std::array<uint8_t, 5> LoadPrologue{0x55, 0x8B, 0xEC, 0x6A, 0xFF};
inline constexpr uintptr_t ClassAddress = 0x00688BD0u;
inline constexpr std::array<uint8_t, 6> ClassPrologue{0x81, 0xEC, 0x04, 0x02, 0x00, 0x00};

}
