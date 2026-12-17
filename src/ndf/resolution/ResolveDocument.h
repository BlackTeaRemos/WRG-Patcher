#pragma once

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
    std::optional<cache::DocumentCache::Entry> cached;
    if (_cache) {
        std::string failure;
        cached = _cache->Load(identity, EVIDENCE_VERSION, &failure);
        if (cached && cached->evidence) {
            try {
                auto evidence = Evidence::Decode(*cached->evidence);
                if (Matches(evidence, source)) {
                    if (PreparationMetrics::Enabled()) {
                        CacheDiagnostic("hit", key.second.c_str());
                    }
                    return {std::move(cached->encoded), cached->checksum, std::move(evidence)};
                }
            } catch (const std::exception &error) {
                CacheDiagnostic("evidence-miss", error.what());
            }
        }
        if (!cached && PreparationMetrics::Enabled()) {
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
    std::optional<Evidence> evidence;
    const auto observer = [&](const composition::Document *pristine, const composition::Document *baseline,
                              const composition::Document &effective,
                              const std::vector<composition::LayerDelta> &layers, bool exactTopology) {
        const bool emitted = !layers.empty() && baseline != &effective;
        evidence = classification::ContentClassification::AnalyzeDocument(pristine, baseline, effective, layers,
                                                                          exactTopology, key.second, emitted);
    };
    auto pristine = ReadMember(source.pristine, key.second);
    Bytes encoded;
    const bool dependent =
        std::any_of(deltas.begin(), deltas.end(), [](const auto &layer) { return layer.format == 2; });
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
        std::map<std::string, classification::ReportPair> contributions;
        auto result = composition::StageResolver::Compose(
            std::move(pristine), ReadMember(source.effective, key.second), deltas, source.baselineOwner, derive,
            [&](const composition::Document *stage, const composition::LayerDelta &layer) {
                auto inspected = classification::DocumentClassifier::InspectLayer(
                    stage, stage ? classification::DocumentClassifier::LabelDependencies(*stage) : 0, layer);
                if ((!stage || stage->originalTopologyUnique) &&
                    classification::TextureRules::Layer(stage, layer) &&
                    (inspected.report.gameplay || inspected.report.presentation || inspected.report.unknown)) {
                    const auto texture =
                        classification::ContentClassification::LocalPresentation("ndf.unit-texture-document/v2");
                    inspected = {texture, texture};
                }
                contributions.emplace(layer.modId, std::move(inspected));
            },
            true);
        observer(result.pristine ? &*result.pristine : nullptr, result.baseline ? &*result.baseline : nullptr,
                 result.document, deltas,
                 (!result.pristine || result.pristine->originalTopologyUnique) &&
                     (!result.baseline || result.baseline->originalTopologyUnique) &&
                     result.document.originalTopologyUnique);
        for (auto &contribution : evidence->layers) {
            const auto found = contributions.find(contribution.modId);
            if (found != contributions.end()) {
                contribution.report = std::move(found->second.report);
                contribution.strictReport = std::move(found->second.strictReport);
            }
        }
        result.pristine.reset();
        result.baseline.reset();
        contributions.clear();
        deltas.clear();
        if (cached) {
            encoded = std::move(cached->encoded);
        } else {
            auto bytes = composition::DocumentWriter::Write(result.document);
            composition::DocumentEmissionValidation::Check(result.document, bytes);
            result.document = {};
            const auto digest = Sha256::Digest(bytes);
            encoded = composition::DocumentCompression::Encode(std::move(bytes));
            if (Sha256::Digest(composition::DocumentCompression::Decode(std::span<const std::uint8_t>(encoded))) !=
                digest) {
                throw std::runtime_error("Dependent NDF compression readback differs");
            }
        }
    } else if (cached) {
        if (pristineDigest == effectiveDigest) {
            composition::DocumentResolver::Inspect(std::move(pristine), deltas, observer);
        } else {
            composition::DocumentResolver::Inspect(std::move(pristine), ReadMember(source.effective, key.second),
                                                   deltas, observer);
        }
        encoded = std::move(cached->encoded);
    } else if (pristineDigest == effectiveDigest) {
        encoded = composition::DocumentResolver::ResolveEncoded(std::move(pristine), deltas, observer);
    } else {
        encoded = composition::DocumentResolver::ResolveEncoded(
            std::move(pristine), ReadMember(source.effective, key.second), deltas, observer);
    }
    if (!evidence) {
        throw std::runtime_error("NDF preparation omitted classification evidence");
    }
    const auto checksum = cached ? cached->checksum : ArchiveDigest(encoded);
    if (_cache) {
        try {
            std::string failure;
            if (!_cache->Store(identity, encoded, checksum, EVIDENCE_VERSION, evidence->Encode(), &failure)) {
                CacheDiagnostic("write-skipped", failure.c_str());
            }
        } catch (const std::exception &error) {
            CacheDiagnostic("evidence-skipped", error.what());
        }
    }
    return {std::move(encoded), checksum, std::move(*evidence)};
}

}
