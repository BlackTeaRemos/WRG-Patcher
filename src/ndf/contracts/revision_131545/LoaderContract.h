#pragma once

#include <array>
#include <cstdint>
#include <string_view>

namespace wrg::ndf::revision_131545 {

inline constexpr std::string_view ExecutableSha256 =
    "5EAA6D6168C9570FF9789BFFB3B2CC16FD908BE61263B12FCC1E8B2F09EFC75D";
inline constexpr uintptr_t ImageBase = 0x00400000u;

inline constexpr uintptr_t LoadAddress = 0x0068A7F0u;
inline constexpr std::array<uint8_t, 5> LoadPrologue{0x55, 0x8B, 0xEC, 0x6A, 0xFF};
inline constexpr uintptr_t ClassAddress = 0x00688BD0u;
inline constexpr std::array<uint8_t, 6> ClassPrologue{0x81, 0xEC, 0x04, 0x02, 0x00, 0x00};

}
