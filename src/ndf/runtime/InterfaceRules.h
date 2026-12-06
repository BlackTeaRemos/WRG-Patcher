#pragma once

#include "../composition/wire/ByteWriter.h"
#include <algorithm>
#include <array>
#include <map>
#include <set>

namespace wrg::ndf {

class InterfaceRules final {
public:
    void Merge(std::span<const std::uint8_t> bytes) {
        composition::ByteReader reader(bytes);
        if (reader.Text(8) != "WGUIOVR2" || reader.Word() != 2) {
            throw std::runtime_error("Invalid interface rule header");
        }
        const auto count = reader.Word();
        const auto target = reader.Read(EXECUTABLE.size());
        const auto features = reader.Word();
        if (count > 256 || features & ~1u || (!count && !features)
            || !std::equal(target.begin(), target.end(), EXECUTABLE.begin())) {
            throw std::runtime_error("Invalid interface rule count or game revision");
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
        _features |= features;
        if (_placements.size() > 256) {
            throw std::runtime_error("Composed interface placements exceed the engine limit");
        }
    }

    bool Present() const { return _features || !_placements.empty(); }

    std::vector<std::uint8_t> Encode() const {
        composition::ByteWriter writer;
        writer.RawText("WGUIOVR2");
        writer.Word(2);
        writer.Word(composition::ByteWriter::Size(_placements.size()));
        writer.Bytes(EXECUTABLE);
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

    inline static constexpr std::array<std::uint8_t, 32> EXECUTABLE{
        0x5e, 0xaa, 0x6d, 0x61, 0x68, 0xc9, 0x57, 0x0f, 0xf9, 0x78, 0x9b, 0xff, 0xb3, 0xb2, 0xcc, 0x16,
        0xfd, 0x90, 0x8b, 0xe6, 0x12, 0x63, 0xb1, 0x2f, 0xcc, 0x1e, 0x8b, 0x2f, 0x09, 0xef, 0xc7, 0x5d
    };
    std::map<Selector, Placement> _placements;
    std::uint32_t _features = 0;
};

}
