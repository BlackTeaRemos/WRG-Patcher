#pragma once

#include "../composition/wire/ByteWriter.h"
#include <algorithm>
#include <array>
#include <map>
#include <optional>
#include <set>

namespace wrg::ndf {

class InterfaceRules final {
public:
    void Merge(std::span<const std::uint8_t> bytes) {
        composition::ByteReader reader(bytes);
        const auto magic = reader.Text(8);
        const auto version = reader.Word();
        const bool legacy = magic == "WGUIOVR2" && version == 2;
        if (!legacy && !(magic == "WGUIOVR3" && version == 3)) {
            throw std::runtime_error("Invalid interface rule header");
        }
        const auto count = reader.Word();
        std::array<std::uint8_t, 32> legacyTarget{};
        if (legacy) {
            const auto target = reader.Read(legacyTarget.size());
            std::copy(target.begin(), target.end(), legacyTarget.begin());
        }
        const auto features = reader.Word();
        if (count > 256 || features & ~1u || (!count && !features)) {
            throw std::runtime_error("Invalid interface rule count or flags");
        }
        std::set<Selector> seen;
        for (std::uint32_t index = 0; index < count; ++index) {
            Selector selector{reader.Word(), reader.Word(), reader.Word()};
            const auto mask = reader.Word();
            if (!mask || mask & ~__Allowed(selector) || !seen.insert(selector).second) {
                throw std::runtime_error("Invalid or duplicate interface selector");
            }
            auto& entry = _placements[selector];
            for (unsigned field = 0; field < entry.frame.size(); ++field) {
                auto value = reader.Word();
                if ((value & 0x7f800000) == 0x7f800000) {
                    throw std::runtime_error("Interface placement requires finite floats");
                }
                if (mask & (1u << field)) {
                    entry.frame[field] = value;
                }
            }
            entry.mask |= mask;
        }
        reader.Finish();
        if (legacy && !_legacyTarget) {
            _legacyTarget = legacyTarget;
        }
        _hasCurrentSchema |= !legacy;
        _features |= features;
        if (_placements.size() > 256) {
            throw std::runtime_error("Composed interface placements exceed the engine limit");
        }
    }

    bool Present() const { return _features || !_placements.empty(); }

    std::vector<std::uint8_t> Encode() const {
        composition::ByteWriter writer;
        const bool legacy = !_hasCurrentSchema && _legacyTarget.has_value();
        writer.RawText(legacy ? "WGUIOVR2" : "WGUIOVR3");
        writer.Word(legacy ? 2 : 3);
        writer.Word(composition::ByteWriter::Size(_placements.size()));
        if (legacy) {
            writer.Bytes(*_legacyTarget);
        }
        writer.Word(_features);
        for (const auto& [selector, placement] : _placements) {
            for (const auto word : selector) {
                writer.Word(word);
            }
            writer.Word(placement.mask);
            for (const auto word : placement.frame) {
                writer.Word(word);
            }
        }
        return std::move(writer).Finish();
    }

private:
    using Selector = std::array<std::uint32_t, 3>;

    struct Placement {
        std::uint32_t mask = 0;
        std::array<std::uint32_t, 16> frame{};
    };

    static std::uint32_t __Allowed(const Selector& selector) {
        const auto [constructor, member, frame] = selector;
        const bool panel = member == UINT32_MAX && frame == 108;
        if (constructor > UINT32_MAX - 0x400000u) {
            return 0;
        }
        switch (constructor + 0x400000u) {
        case 0x11b0be0: return panel ? 0x0f1f : 0;
        case 0x11b0ec0: return panel ? 0x0f3f : 0;
        case 0x11c3630: return panel ? 0xfff3 : 0;
        case 0x11c27c0: case 0x11c3420: case 0x11d2690: case 0x1200800: case 0x1246ca0:
            return panel ? 0xffff : 0;
        case 0x11e8790: return panel || (member == 200 && frame == 44) ? 0xffff : 0;
        case 0x1250a90: return frame == 108 && member >= 188 && member <= 220 && member % 4 == 0 ? 0xffff : 0;
        case 0x12e6320: return panel || (frame == 108 && (member == 196 || member == 200 || member == 208)) ? 0xffff : 0;
        case 0x12b0710: return (frame == 108 && (member == 168 || member == 172 || member == 224 || member == 232 || member == 240))
            || (member == 296 && frame == 52) ? 0xffff : 0;
        default: return 0;
        }
    }

    std::optional<std::array<std::uint8_t, 32>> _legacyTarget;
    bool _hasCurrentSchema = false;
    std::map<Selector, Placement> _placements;
    std::uint32_t _features = 0;
};

}
