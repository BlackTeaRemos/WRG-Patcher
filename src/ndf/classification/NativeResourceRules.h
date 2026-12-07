#pragma once

#include "../compatibility/native_pack/LayerPath.h"
#include <algorithm>
#include <bit>
#include <cstdint>
#include <span>
#include <string_view>
#include <stdexcept>

namespace wrg::ndf::classification {

class NativeResourceRules final {
public:
    static bool Candidate(const std::string &member) {
        try {
            const auto path = LayerPath::Lower(LayerPath::Relative(member));
            return (path.starts_with("pc/texture/assets/3d/units/") && path.ends_with(".tgv")) ||
                   (path.starts_with("allplatforms/sound/assets/sons/") && path.ends_with(".ess")) ||
                   Localization(path);
        } catch (const std::exception &) {
            return false;
        }
    }

    static const char *Inspect(const std::string &member, std::span<const std::uint8_t> bytes) {
        const auto path = LayerPath::Lower(LayerPath::Relative(member));
        try {
            if (path.starts_with("pc/texture/assets/3d/units/") && path.ends_with(".tgv") && Tgv(bytes)) {
                return "native.unit-texture/v2";
            }
            if (path.starts_with("allplatforms/sound/assets/sons/") && path.ends_with(".ess") && Ess(bytes)) {
                return "native.sound-payload/v2";
            }
            if (Localization(path) && Dic(bytes)) {
                return "native.localization/v2";
            }
        } catch (const std::out_of_range &) {
        }
        return nullptr;
    }

private:
    static std::uint32_t Word(std::span<const std::uint8_t> bytes, std::size_t offset, bool big = false) {
        if (offset > bytes.size() || bytes.size() - offset < 4) {
            throw std::out_of_range("Incomplete native presentation resource");
        }
        std::uint32_t value = 0;
        for (std::size_t index = 0; index < 4; ++index) {
            value |= static_cast<std::uint32_t>(bytes[offset + index]) << (8 * (big ? 3 - index : index));
        }
        return value;
    }

    static bool Tgv(std::span<const std::uint8_t> bytes) {
        const auto width = Word(bytes, 8), height = Word(bytes, 12);
        if (!width || !height || width > 16384 || height > 16384 || Word(bytes, 16) != width ||
            Word(bytes, 20) != height) {
            return false;
        }
        const auto layout = Word(bytes, 24);
        const auto levels = layout & 0xffffu, formatLength = layout >> 16;
        if (!levels || levels > std::bit_width((std::min)(width, height)) || formatLength > 32 ||
            bytes.size() < 28u + formatLength) {
            return false;
        }
        auto format = std::string_view(reinterpret_cast<const char *>(bytes.data() + 28), formatLength);
        if (format.ends_with("_SRGB")) {
            format.remove_suffix(5);
        }
        std::uint32_t blockEdge = 4, elementBytes = 16;
        if (format == "DXT1") {
            elementBytes = 8;
        } else if (format == "DXT3" || format == "DXT5") {
        } else if (format == "A8R8G8B8" || format == "X8R8G8B8") {
            blockEdge = 1;
            elementBytes = 4;
        } else {
            return false;
        }
        const std::size_t table = (28u + formatLength + 16u + 3u) & ~std::size_t{3};
        std::size_t previousEnd = table + levels * 8u;
        if (previousEnd > bytes.size()) {
            return false;
        }
        for (std::uint32_t ordinal = 0; ordinal < levels; ++ordinal) {
            const auto start = Word(bytes, table + ordinal * 4u);
            const auto length = Word(bytes, table + (levels + ordinal) * 4u);
            if (start < previousEnd || start % 4 || !length || start > bytes.size() || length > bytes.size() - start) {
                return false;
            }
            const auto payload = bytes.subspan(start, length);
            const auto level = levels - ordinal - 1;
            const auto levelWidth = (std::max)(width >> level, 1u);
            const auto levelHeight = (std::max)(height >> level, 1u);
            const auto expected =
                ((levelWidth + blockEdge - 1) / blockEdge) * ((levelHeight + blockEdge - 1) / blockEdge) * elementBytes;
            const auto magic = length >= 4 ? Word(payload, 0) : 0;
            if (magic == 0x4f50495a) {
                if (length <= 8 || Word(payload, 4) != expected) {
                    return false;
                }
            } else if (magic == 0x4454535a || length != expected) {
                return false;
            }
            previousEnd = static_cast<std::size_t>(start) + length;
        }
        return bytes.size() % 4 == 0 && bytes.size() - previousEnd < 4 &&
               std::all_of(bytes.begin() + previousEnd, bytes.end(), [](auto value) { return value == 0; });
    }

    static bool Ess(std::span<const std::uint8_t> bytes) {
        if (bytes.size() < 28 || Word(bytes, 0) != 0x02020001 || bytes[4] > 1 || (bytes[5] != 1 && bytes[5] != 2)) {
            return false;
        }
        const auto rate = (static_cast<unsigned>(bytes[6]) << 8) | bytes[7];
        const auto frames = Word(bytes, 8, true);
        const auto loopStart = Word(bytes, 12, true), loopEnd = Word(bytes, 16, true);
        if (!rate || !frames || loopStart > loopEnd || loopEnd > frames) {
            return false;
        }
        const auto samplesPerBlock = 1024u / bytes[5];
        const auto blocks = frames / samplesPerBlock + (frames % samplesPerBlock != 0);
        if (blocks > (bytes.size() - 20) / 4) {
            return false;
        }
        const auto dataStart = 20u + blocks * 4u;
        const auto dataLength = bytes.size() - dataStart;
        std::uint32_t previousEnd = 0;
        for (std::uint32_t index = 0; index < blocks; ++index) {
            const auto end = Word(bytes, 20u + index * 4u, true);
            if (end <= previousEnd || end > dataLength || end - previousEnd < 20u * bytes[5] + 4u) {
                return false;
            }
            previousEnd = end;
        }
        return previousEnd == dataLength;
    }

    static bool Localization(const std::string &path) {
        constexpr std::string_view prefix = "pc/localisation/";
        if (!path.starts_with(prefix)) {
            return false;
        }
        const auto languageEnd = path.find('/', prefix.size());
        if (languageEnd == std::string::npos) {
            return false;
        }
        const auto tail = std::string_view(path).substr(languageEnd + 1);
        return tail == "localisation/unites.dic" || tail == "localisation/interface_ingame.dic" ||
               tail == "localisation/interface_outgame.dic" || tail == "localisation/event_popup.dic" ||
               tail == "localisation/battlegroup.dic" || tail == "localisation/maps.dic";
    }

    static bool Dic(std::span<const std::uint8_t> bytes) {
        if (Word(bytes, 0) != 0x44415254) {
            return false;
        }
        const auto entries = Word(bytes, 4);
        if (!entries || bytes.size() < 24 || entries - 1 > (bytes.size() - 24) / 16) {
            return false;
        }
        const auto count = entries - 1;
        const auto tableEnd = 16u + count * 16u;
        const auto blobStart = tableEnd + 8u;
        const auto blobEnd = Word(bytes, tableEnd);
        const auto trailerUnits = Word(bytes, tableEnd + 4u);
        if (blobEnd < blobStart || blobEnd > bytes.size() || trailerUnits != (bytes.size() - blobEnd) / 2 ||
            (bytes.size() - blobEnd) % 2) {
            return false;
        }
        for (std::uint32_t index = 0; index < count; ++index) {
            const auto record = 16u + index * 16u;
            const auto start = Word(bytes, record), units = Word(bytes, record + 4u);
            if (start < blobStart || start % 2 || start > blobEnd || units > (blobEnd - start) / 2) {
                return false;
            }
            bool highSurrogate = false;
            for (std::uint32_t unit = 0; unit < units; ++unit) {
                const auto offset = start + unit * 2u;
                const auto value =
                    static_cast<unsigned>(bytes[offset]) | (static_cast<unsigned>(bytes[offset + 1]) << 8);
                if (highSurrogate) {
                    if (value < 0xdc00 || value > 0xdfff) {
                        return false;
                    }
                    highSurrogate = false;
                } else if (value >= 0xd800 && value <= 0xdbff) {
                    highSurrogate = true;
                } else if (value >= 0xdc00 && value <= 0xdfff) {
                    return false;
                }
            }
            if (highSurrogate) {
                return false;
            }
        }
        return true;
    }
};

}
