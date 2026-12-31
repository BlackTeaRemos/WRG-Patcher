#pragma once

#include "../composition/wire/SingleLayerSnapshot.h"

namespace wrg::ndf {

inline DocumentRepository::Prepared DocumentRepository::ResolveDocument(const Key &key, const Source &source) const {
    const auto pristineDigest = MemberDigest(source.pristine, key.second);
    const auto effectiveDigest = MemberDigest(source.effective, key.second);
    std::vector<cache::DocumentCache::Layer> identities;
    identities.reserve(source.layers.size());
    for (const auto &layer : source.layers) {
        composition::ByteWriter snapshot;
        snapshot.RawText("WGRD-NDAF-RECORD-1");
        snapshot.Word(layer.payloadSize);
        snapshot.Word(layer.provenanceSize);
        snapshot.Bytes(layer.archive->RangeDigest(layer.offset, layer.payloadSize + layer.provenanceSize));
        if (layer.documentDigest) {
            snapshot.Bytes(*layer.documentDigest);
        }
        auto digest = Sha256::Digest(std::move(snapshot).Finish());
        if (layer.stackIdentity) {
            composition::ByteWriter bound;
            bound.Bytes(digest);
            bound.Bytes(*layer.stackIdentity);
            bound.Text(source.baselineOwner);
            bound.Byte(layer.identityDigest ? 1 : 0);
            if (layer.identityDigest) {
                bound.Bytes(*layer.identityDigest);
            }
            digest = Sha256::Digest(std::move(bound).Finish());
        }
        identities.push_back({layer.owner, digest});
    }
    const auto identity = cache::DocumentCache::Key(key.first, key.second, pristineDigest, effectiveDigest,
                                                    identities, CACHE_VERSIONS);
    if (_cache) {
        std::string failure;
        if (auto cached = _cache->Load(identity, &failure)) {
            if (PreparationMetrics::Enabled()) {
                CacheDiagnostic("hit", key.second.c_str());
            }
            return {std::move(cached->encoded), cached->checksum};
        }
        if (PreparationMetrics::Enabled()) {
            CacheDiagnostic("miss", failure.c_str());
        }
    }
    std::vector<composition::LayerDelta> deltas;
    deltas.reserve(source.layers.size());
    for (const auto &layer : source.layers) {
        auto &delta = deltas.emplace_back();
        delta.modId = layer.owner;
        delta.path = key.second;
        delta.format = layer.format;
        delta.declaredBaseline = layer.stackIdentity;
        delta.admittedBaseline = layer.stackIdentity;
        delta.admittedIdentity = layer.identityDigest;
    }
    const auto derive = [&](std::size_t index, composition::LayerDelta &delta,
                            const composition::Document *parent, const std::optional<Digest> &digest) {
        const auto &layer = source.layers.at(index);
        if (bool(layer.documentDigest) != bool(layer.identityDigest)) {
            throw std::runtime_error("Incomplete parent NDF identity");
        }
        if (layer.documentDigest && *layer.documentDigest != digest.value_or(
                Sha256::Digest(std::span<const std::uint8_t>{}))) {
            throw std::runtime_error("Dependent NDF document differs from its declared parent");
        }
        delta.baseline = digest;
        composition::DocumentSnapshot::Derive(
            delta, parent, layer.archive->Read(layer.offset, layer.payloadSize),
            layer.archive->Read(layer.offset + layer.payloadSize, layer.provenanceSize));
    };
    auto pristine = ReadMember(source.pristine, key.second);
    Bytes encoded;
    const bool dependent =
        std::any_of(deltas.begin(), deltas.end(), [](const auto &layer) { return layer.format == 2; });
    if (source.layers.size() == 1 && pristine && pristineDigest == effectiveDigest &&
        source.layers.front().format == 1 && !source.layers.front().stackIdentity &&
        !source.layers.front().documentDigest && !source.layers.front().identityDigest) {
        const auto &layer = source.layers.front();
        auto payload = layer.archive->Read(layer.offset, layer.payloadSize);
        const auto usable = composition::SingleLayerSnapshot::Validate(
            deltas.front(), *pristine, payload,
            layer.archive->Read(layer.offset + layer.payloadSize, layer.provenanceSize));
        if (usable) {
            pristine.reset();
            encoded = composition::SingleLayerSnapshot::Encode(std::move(payload));
        }
    }
    if (encoded.empty()) {
        if (!dependent && !deltas.empty()) {
            std::optional<composition::Document> reference;
            std::optional<Digest> digest;
            if (pristine) {
                auto decoded = composition::DocumentCompression::Decode(std::span<const std::uint8_t>(*pristine));
                digest = Sha256::Digest(decoded);
                reference = composition::DocumentReader::Read(decoded);
            }
            for (std::size_t index = 0; index < deltas.size(); ++index) {
                derive(index, deltas[index], reference ? &*reference : nullptr, digest);
            }
        }
        if (dependent) {
            auto document = composition::StageResolver::Compose(
                std::move(pristine), ReadMember(source.effective, key.second), deltas, source.baselineOwner, derive);
            deltas.clear();
            auto bytes = composition::DocumentWriter::Write(document);
            composition::DocumentEmissionValidation::Check(document, bytes);
            document = {};
            const auto digest = Sha256::Digest(bytes);
            encoded = composition::DocumentCompression::Encode(std::move(bytes));
            if (Sha256::Digest(composition::DocumentCompression::Decode(std::span<const std::uint8_t>(encoded))) !=
                digest) {
                throw std::runtime_error("Dependent NDF compression readback differs");
            }
        } else if (pristineDigest == effectiveDigest) {
            encoded = composition::DocumentResolver::ResolveEncoded(std::move(pristine), deltas);
        } else {
            encoded = composition::DocumentResolver::ResolveEncoded(
                std::move(pristine), ReadMember(source.effective, key.second), deltas);
        }
    }
    const auto checksum = ArchiveDigest(encoded);
    if (_cache) {
        std::string failure;
        if (!_cache->Store(identity, encoded, checksum, &failure)) {
            CacheDiagnostic("write-skipped", failure.c_str());
        }
    }
    return {std::move(encoded), checksum};
}

}
