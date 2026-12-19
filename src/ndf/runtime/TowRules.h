#pragma once

#include "../composition/wire/ByteWriter.h"
#include "../compatibility/native_pack/LayerPath.h"
#include "../../extensions/trust/Sha256.h"
#include <map>

namespace wrg::ndf {

class TowRules final {
public:
    using Digest = std::array<std::uint8_t, 32>;

    void Merge(std::span<const std::uint8_t> bytes, const std::string& tier) {
        composition::ByteReader reader(bytes);
        if (reader.Text(8) != "TWRULE03" || reader.Word() != 3) {
            throw std::runtime_error("Invalid TOW selection rules");
        }
        const auto missiles = reader.Word();
        const auto spawns = reader.Word();
        const auto weapons = reader.Word();
        const auto length = reader.Word();
        if (missiles > 256 || spawns > 256 || weapons > 256 || !(missiles + spawns + weapons)
            || !length || length > 240) {
            throw std::runtime_error("Invalid TOW selection rule count or path length");
        }
        const auto fingerprint = reader.Read(32);
        reader.Read(32);
        const auto expected = __Fingerprint(bytes);
        if (!std::equal(fingerprint.begin(), fingerprint.end(), expected.begin())
            || LayerPath::Lower(LayerPath::Relative(reader.Text(length))) != LayerPath::Lower(tier)) {
            throw std::runtime_error("TOW selection rules do not match their declared tier");
        }
        for (std::uint32_t index = 0; index < missiles; ++index) {
            auto guid = __Guid(reader);
            auto flags = reader.Word();
            if (flags & ~15u) {
                throw std::runtime_error("Invalid TOW missile flags");
            }
            _missiles.insert_or_assign(guid, flags);
        }
        for (std::uint32_t index = 0; index < spawns; ++index) {
            auto missile = __Guid(reader);
            _spawns.insert_or_assign(missile, __Guid(reader));
        }
        for (std::uint32_t index = 0; index < weapons; ++index) {
            auto guid = __Guid(reader);
            auto flags = reader.Word();
            if (flags != 1) {
                throw std::runtime_error("Invalid TOW weapon ordering flags");
            }
            _weapons.insert_or_assign(guid, flags);
        }
        reader.Finish();
        if (_missiles.size() > 256 || _spawns.size() > 256 || _weapons.size() > 256) {
            throw std::runtime_error("Composed TOW selection rules exceed the engine limit");
        }
    }

    bool Present() const { return !_missiles.empty() || !_spawns.empty() || !_weapons.empty(); }

    std::vector<std::uint8_t> Encode(const std::string& tier, const Digest& pack) const {
        composition::ByteWriter writer;
        writer.RawText("TWRULE03");
        writer.Word(3);
        writer.Word(composition::ByteWriter::Size(_missiles.size()));
        writer.Word(composition::ByteWriter::Size(_spawns.size()));
        writer.Word(composition::ByteWriter::Size(_weapons.size()));
        writer.Word(composition::ByteWriter::Size(tier.size()));
        const Digest blank{};
        writer.Bytes(blank);
        writer.Bytes(pack);
        writer.RawText(tier);
        for (const auto& [guid, flags] : _missiles) {
            writer.Bytes(guid);
            writer.Word(flags);
        }
        for (const auto& [guid, unit] : _spawns) {
            writer.Bytes(guid);
            writer.Bytes(unit);
        }
        for (const auto& [guid, flags] : _weapons) {
            writer.Bytes(guid);
            writer.Word(flags);
        }
        auto result = std::move(writer).Finish();
        const auto fingerprint = __Fingerprint(result);
        std::copy(fingerprint.begin(), fingerprint.end(), result.begin() + 28);
        return result;
    }

private:
    using Guid = std::array<std::uint8_t, 16>;

    static Guid __Guid(composition::ByteReader& reader) {
        Guid result;
        const auto bytes = reader.Read(result.size());
        std::copy(bytes.begin(), bytes.end(), result.begin());
        return result;
    }

    static Digest __Fingerprint(std::span<const std::uint8_t> bytes) {
        Sha256 fingerprint;
        fingerprint.Update(bytes.first(28));
        fingerprint.Update(bytes.subspan(60));
        return fingerprint.Finish();
    }

    std::map<Guid, std::uint32_t> _missiles;
    std::map<Guid, Guid> _spawns;
    std::map<Guid, std::uint32_t> _weapons;
};

}
