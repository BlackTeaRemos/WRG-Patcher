#pragma once

#include "../model/StageIdentity.h"
#include <algorithm>
#include <string>

namespace wrg::ndf::composition {

class SnapshotBinding final {
public:
    using Digest = LayerDelta::Digest;
    using Bytes = std::span<const std::uint8_t>;

    static std::string Resource(const Digest &stage, const std::string &family, const std::string &member,
                                const std::optional<Digest> &parent, Bytes payload) {
        ByteWriter writer;
        writer.RawText("WGRD-RESOURCE-FILE-2");
        writer.Bytes(stage);
        writer.Bytes(__Text(__Canonical(family)));
        writer.Bytes(__Text(__Canonical(member)));
        __Optional(writer, parent);
        writer.Bytes(Sha256::Digest(payload));
        return StageIdentity::Hex(Sha256::Digest(std::move(writer).Finish()));
    }

    static void Verify(const LayerDelta &layer, Bytes payload, Bytes provenance) {
        if (provenance.size() < 32) {
            throw std::runtime_error("Missing NDF snapshot binding");
        }
        ByteWriter writer;
        writer.RawText("WGRD-NDF-SNAPSHOT-1");
        writer.Bytes(__Text(layer.modId));
        writer.Bytes(__Text(__Canonical(layer.path)));
        __Optional(writer, layer.declaredBaseline);
        __Optional(writer, layer.baseline);
        writer.Bytes(Sha256::Digest(payload));
        Sha256 hash;
        hash.Update(std::move(writer).Finish());
        hash.Update(provenance.subspan(32));
        const auto expected = hash.Finish();
        if (!std::equal(expected.begin(), expected.end(), provenance.begin())) {
            throw std::runtime_error("NDF file, parent or identities changed for " + layer.path);
        }
    }

private:
    static void __Optional(ByteWriter &writer, const std::optional<Digest> &value) {
        writer.Byte(value ? 1 : 0);
        if (value) {
            writer.Bytes(*value);
        }
    }

    static Digest __Text(const std::string &value) {
        return Sha256::Digest({reinterpret_cast<const std::uint8_t *>(value.data()), value.size()});
    }

    static std::string __Canonical(std::string value) {
        for (auto &character : value) {
            if (character == '\\') {
                character = '/';
            } else if (character >= 'A' && character <= 'Z') {
                character = static_cast<char>(character + 'a' - 'A');
            }
        }
        return value;
    }
};

}
