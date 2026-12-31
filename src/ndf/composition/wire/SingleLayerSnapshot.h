#pragma once

#include "LayerDeltaReader.h"
#include "SnapshotBinding.h"
#include "SnapshotIndex.h"
#include "compression/DocumentCompression.h"
#include <algorithm>
#include <string_view>

namespace wrg::ndf::composition {

class SingleLayerSnapshot final {
public:
    using Bytes = std::span<const std::uint8_t>;
    using Buffer = std::vector<std::uint8_t>;

    static bool Validate(LayerDelta &layer, Bytes pristine, Bytes payload, Bytes provenance) {
        if (layer.format != 1 || layer.declaredBaseline || layer.admittedBaseline || layer.admittedIdentity) {
            throw std::runtime_error("Expected a standalone NDF snapshot");
        }
        const auto parent = __Parent(layer, pristine);
        SnapshotBinding::Verify(layer, payload, provenance);
        const SnapshotIndex edited(payload);
        if (!edited.CanPublish(parent, payload)) {
            return false;
        }
        const auto inherited = __Identities(layer.modId, parent, edited, provenance.subspan(32));
        __Descriptors(parent, edited, inherited);
        return true;
    }

    static Buffer Encode(Buffer payload) {
        const auto expected = Sha256::Digest(payload);
        const auto length = payload.size();
        auto encoded = DocumentCompression::Encode(std::move(payload));
        const auto decoded = DocumentCompression::Decode(Bytes(encoded));
        if (decoded.size() != length || Sha256::Digest(decoded) != expected) {
            throw std::runtime_error("Single-layer NDF compression readback differs");
        }
        return encoded;
    }

private:
    static SnapshotIndex __Parent(LayerDelta &layer, Bytes pristine) {
        const auto native = DocumentCompression::Decode(pristine);
        layer.baseline = Sha256::Digest(native);
        return SnapshotIndex(native);
    }

    static std::vector<std::uint32_t> __Identities(const std::string &owner, const SnapshotIndex &parent,
                                                   const SnapshotIndex &edited, Bytes provenance) {
        ByteReader reader(provenance);
        if (reader.Text(8) != std::string("WGRDNID\0", 8) || reader.Word() != 1 ||
            reader.Count(5) != edited.Count()) {
            throw std::runtime_error("Invalid full document identity map");
        }
        std::vector<std::uint32_t> inherited(edited.Count(), UINT32_MAX);
        std::vector<std::string_view> encoded;
        encoded.reserve(edited.Count());
        for (std::uint32_t slot = 0; slot < edited.Count(); ++slot) {
            const auto start = reader.Position();
            const auto identity = LayerDeltaReader::ReadIdentity(reader);
            const auto key = provenance.subspan(start, reader.Position() - start);
            encoded.emplace_back(reinterpret_cast<const char *>(key.data()), key.size());
            if (identity.kind == ObjectIdentity::Kind::ADDED) {
                if (identity.owner != owner) {
                    throw std::runtime_error("New NDF object belongs to a different layer");
                }
                continue;
            }
            if (identity.origin >= parent.Count() || parent.ClassAt(identity.origin) != edited.ClassAt(slot)) {
                throw std::runtime_error("Invalid NDF snapshot object origin or class");
            }
            if (identity.kind == ObjectIdentity::Kind::VANILLA) {
                inherited[slot] = identity.origin;
            }
        }
        if (reader.Word() != 0) {
            throw std::runtime_error("Full document contains deletion records");
        }
        reader.Finish();
        std::sort(encoded.begin(), encoded.end());
        if (std::adjacent_find(encoded.begin(), encoded.end()) != encoded.end()) {
            throw std::runtime_error("Distinct NDF instances claimed the same semantic identity");
        }
        return inherited;
    }

    static void __Descriptors(const SnapshotIndex &parent, const SnapshotIndex &edited,
                              const std::vector<std::uint32_t> &inherited) {
        const auto &existing = parent.DescriptorIds();
        for (const auto &[id, slots] : edited.DescriptorIds()) {
            if (slots.size() < 2) {
                continue;
            }
            const auto before = existing.find(id);
            for (const auto slot : slots) {
                if (before == existing.end() || !std::binary_search(
                        before->second.begin(), before->second.end(), inherited.at(slot))) {
                    throw std::runtime_error("NDF composition introduces a DescriptorId collision");
                }
            }
        }
    }
};

}
