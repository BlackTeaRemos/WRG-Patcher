#pragma once

#include <cstdint>
#include <string_view>

namespace wrg::ndf::overlay {

inline constexpr std::string_view FILE_NAME = "overlay.ndaf";
inline constexpr std::string_view MAGIC = "WGRNDAF1";
inline constexpr std::uint32_t INDEPENDENT = 5;
inline constexpr std::uint32_t DEPENDENT = 6;
inline constexpr std::uint32_t HEADER_BYTES = 12;
inline constexpr std::uint32_t MAX_INDEX_BYTES = 32u * 1024u * 1024u;
inline constexpr std::uint32_t MAX_RECORDS = 131072;
inline constexpr std::uint32_t MAX_RECORD_BYTES = 512u * 1024u * 1024u;

}
