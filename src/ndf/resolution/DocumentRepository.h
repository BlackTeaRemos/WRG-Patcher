#pragma once

#include "../cache/DocumentCache.h"
#include "../classification/ContentClassification.h"
#include "../compatibility/native_pack/ArchiveReader.h"
#include "../composition/DocumentResolver.h"
#include "../composition/StageResolver.h"
#include "../memory/PreparationHeap.h"
#include "PreparationWorkers.h"
#include "ndf/RuntimeApi.h"
#include <list>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <vector>

namespace wrg::ndf {

class DocumentRepository final {
public:
    using Bytes = std::vector<std::uint8_t>;
    using Evidence = classification::DocumentEvidence;
    using Observer = std::function<void(const std::string &, const std::string &, const Evidence &)>;
    static constexpr std::uint32_t MAXIMUM_LAYER_BYTES = 512u * 1024u * 1024u;

    struct LayerSource {
        std::shared_ptr<const ArchiveFile> file;
        std::string owner;
        std::optional<cache::DocumentCache::Digest> digest;
        std::uint32_t format = 1;
        std::optional<cache::DocumentCache::Digest> stackIdentity;
        std::optional<cache::DocumentCache::Digest> documentDigest;
        std::optional<cache::DocumentCache::Digest> identityDigest;
    };

    void Observe(Observer observer) { _observer = std::move(observer); }

    void Cache(const std::wstring &path) {
        try {
            _cache = std::make_unique<cache::DocumentCache>(path);
        } catch (const std::exception &error) {
            CacheDiagnostic("disabled", error.what());
        }
    }

    void Add(const std::string &family, const std::string &key, std::shared_ptr<const ArchiveReader> pristine,
             std::shared_ptr<const ArchiveReader> effective, std::vector<LayerSource> layers,
             std::string baselineOwner = {}) {
        if (layers.empty() || layers.size() > 32) {
            throw std::runtime_error("Invalid captured NDF route layer count");
        }
        std::uint64_t extent = 0;
        for (const auto &layer : layers) {
            if (!layer.file || !layer.file->Length() || layer.owner.empty()) {
                throw std::runtime_error("Invalid captured NDF layer source");
            }
            extent += layer.file->Length();
            if (extent > MAXIMUM_LAYER_BYTES) {
                throw std::runtime_error("Captured NDF route exceeds aggregate layer extent");
            }
        }
        auto source = std::make_shared<Source>();
        source->pristine = std::move(pristine);
        source->effective = std::move(effective);
        source->layers = std::move(layers);
        source->baselineOwner = std::move(baselineOwner);
        if (!_entries.emplace(Key{family, key}, std::move(source)).second) {
            throw std::runtime_error("Duplicate captured NDF route");
        }
    }

    void Prepare(const std::string &family) {
        const PreparationMetrics::Scope stage(L"document-preparation");
        std::vector<std::pair<Key, std::shared_ptr<Source>>> routes;
        std::vector<std::uint64_t> costs;
        for (const auto &[key, source] : _entries) {
            if (key.first != family || source->encoded || source->prepared) {
                continue;
            }
            routes.emplace_back(key, source);
            costs.push_back(WorkingBytes(*source, key.second));
        }
        std::vector<std::vector<std::string>> failures(routes.size());
        for (std::size_t first = 0; first < routes.size();) {
            const auto budget = PreparationWorkers::Budget();
            std::size_t count = 1;
            auto estimate = costs[first];
            while (count < 4 && first + count < routes.size() && estimate <= budget &&
                   costs[first + count] <= budget - estimate) {
                estimate += costs[first + count++];
            }
            PreparationWorkers::Run(std::span(costs).subspan(first, count), [&](std::size_t index) {
                const auto &[key, source] = routes[first + index];
                try {
                    source->prepared = ResolveSource(key, *source);
                    if (source->prepared->encoded.empty()) {
                        throw std::runtime_error("Empty composed NDF document");
                    }
                } catch (const composition::CompositionConflict &error) {
                    auto &details = failures[first + index];
                    details.reserve(error.Details().size());
                    const auto context = SourceContext(key, *source);
                    for (const auto &detail : error.Details()) {
                        details.push_back(detail + " | " + context);
                    }
                    source->prepared.reset();
                } catch (const std::exception &error) {
                    failures[first + index].push_back(std::string(error.what()) + " | " + SourceContext(key, *source));
                    source->prepared.reset();
                }
            });
            for (std::size_t index = first; index < first + count; ++index) {
                const auto &[key, source] = routes[index];
                if (!failures[index].empty()) {
                    continue;
                }
                auto &prepared = *source->prepared;
                const auto remaining = MAXIMUM_RESIDENT_BYTES - _residentBytes;
                if (prepared.encoded.size() <= remaining && prepared.encoded.capacity() > remaining) {
                    Bytes compact(prepared.encoded.begin(), prepared.encoded.end());
                    prepared.encoded.swap(compact);
                }
                if (prepared.encoded.empty() || prepared.encoded.capacity() > remaining) {
                    failures[index].push_back("Changed NDF allocations exceed the 512 MiB session residency budget | " +
                                              SourceContext(key, *source));
                    source->prepared.reset();
                    continue;
                }
                _residentBytes += prepared.encoded.capacity();
                if (_observer) {
                    _observer(key.first, key.second, prepared.evidence);
                }
                prepared.evidence = {};
            }
            first += count;
        }
        std::vector<std::string> conflicts;
        for (auto &details : failures) {
            for (auto &detail : details) {
                CompositionDiagnostic(detail);
                conflicts.push_back(std::move(detail));
            }
        }
        if (!conflicts.empty()) {
            throw composition::CompositionConflict(std::move(conflicts));
        }
    }

    std::array<std::uint8_t, 16> Checksum(const std::string &family, const std::string &key) const {
        const auto &source = Find(family, key);
        if (!source->prepared) {
            throw std::runtime_error("NDF checksum requested before preparation");
        }
        return source->prepared->checksum;
    }

    Bytes TakeEncoded(const std::string &family, const std::string &key) {
        const std::lock_guard lock(_read);
        const auto &source = Find(family, key);
        if (!source->prepared || source->prepared->encoded.empty()) {
            throw std::runtime_error("NDF bytes requested before preparation or after transfer");
        }
        return std::move(source->prepared->encoded);
    }

    void Publish(const std::string &family, const std::string &key, std::shared_ptr<const Bytes> encoded) {
        const std::lock_guard lock(_read);
        const auto &source = Find(family, key);
        if (source->encoded || !source->prepared || !source->prepared->encoded.empty() || !encoded ||
            encoded->empty()) {
            throw std::runtime_error("Invalid composed NDF publication");
        }
        source->encoded = std::move(encoded);
        source->pristine.reset();
        source->effective.reset();
        source->layers.clear();
        source->prepared.reset();
    }

    std::optional<Bytes> Read(const WrgNdfWideSpan *family, const WrgNdfWideSpan *member) const {
        const auto document = ReadShared(family, member);
        return document ? std::optional<Bytes>{**document} : std::nullopt;
    }

    std::optional<std::shared_ptr<const Bytes>> ReadShared(const WrgNdfWideSpan *family,
                                                           const WrgNdfWideSpan *member) const {
        const PreparationMetrics::Scope stage(L"native-document-read");
        if (!family || !member || !family->data || !member->data || !family->size || !member->size ||
            family->size > 4096 || member->size > 4096) {
            throw std::runtime_error("Invalid NDF route arguments");
        }
        const std::wstring pack(family->data, family->size), path(member->data, member->size);
        if (pack.find(L'\0') != std::wstring::npos || path.find(L'\0') != std::wstring::npos) {
            throw std::runtime_error("Invalid NDF route arguments");
        }
        const Key key{LayerPath::Family(wrg::mods::MetadataFile::Utf8(pack.c_str())),
                      LayerPath::Lower(LayerPath::Member(wrg::mods::MetadataFile::Utf8(path.c_str())))};
        std::shared_ptr<Source> source;
        {
            const std::lock_guard lock(_read);
            const auto found = _entries.find(key);
            if (found == _entries.end()) {
                return std::nullopt;
            }
            source = found->second;
            if (!source->encoded) {
                throw std::runtime_error("NDF route was read before virtual-document admission");
            }
        }
        if (composition::DocumentCompression::Uncompressed(*source->encoded)) {
            return source->encoded;
        }
        const std::lock_guard decode(source->decode);
        {
            const std::lock_guard lock(_read);
            for (auto entry = _decoded.begin(); entry != _decoded.end(); ++entry) {
                if (entry->source == source.get()) {
                    const auto bytes = entry->bytes;
                    _decoded.splice(_decoded.begin(), _decoded, entry);
                    return bytes;
                }
            }
        }
        auto bytes = std::make_shared<const Bytes>(
            composition::DocumentCompression::Decode(std::span<const std::uint8_t>(*source->encoded)));
        if (bytes->capacity() <= MAXIMUM_DECODED_BYTES) {
            const std::lock_guard lock(_read);
            while (!_decoded.empty() && (_decoded.size() >= MAXIMUM_DECODED_DOCUMENTS ||
                                         bytes->capacity() > MAXIMUM_DECODED_BYTES - _decodedBytes)) {
                _decodedBytes -= _decoded.back().bytes->capacity();
                _decoded.pop_back();
            }
            try {
                _decoded.push_front({source.get(), bytes});
                _decodedBytes += bytes->capacity();
            } catch (const std::bad_alloc &) {
            }
        }
        return bytes;
    }

private:
    using Key = std::pair<std::string, std::string>;
    using Digest = cache::DocumentCache::Digest;
    static constexpr std::size_t MAXIMUM_RESIDENT_BYTES = 512u * 1024u * 1024u;
    static constexpr std::size_t MAXIMUM_DECODED_BYTES = 32u * 1024u * 1024u;
    static constexpr std::size_t MAXIMUM_DECODED_DOCUMENTS = 128;
    static constexpr cache::DocumentCache::Versions CACHE_VERSIONS{5, 7, 1};
    static constexpr cache::DocumentCache::EvidenceVersion EVIDENCE_VERSION{
        Evidence::FORMAT_VERSION, Evidence::RULE_VERSION, Evidence::PROJECTION_VERSION};

    struct Prepared {
        Bytes encoded;
        std::array<std::uint8_t, 16> checksum{};
        Evidence evidence;
    };

    struct Source {
        std::shared_ptr<const ArchiveReader> pristine;
        std::shared_ptr<const ArchiveReader> effective;
        std::vector<LayerSource> layers;
        std::string baselineOwner;
        std::optional<Prepared> prepared;
        std::shared_ptr<const Bytes> encoded;
        std::mutex decode;
    };

    struct Decoded {
        const Source *source;
        std::shared_ptr<const Bytes> bytes;
    };

    const std::shared_ptr<Source> &Find(const std::string &family, const std::string &key) const {
        const auto found = _entries.find({family, key});
        if (found == _entries.end()) {
            throw std::runtime_error("Unknown captured NDF route");
        }
        return found->second;
    }

    static std::string SourceContext(const Key &key, const Source &source) {
        std::string result = "document=" + key.first + "/" + key.second;
        result += " effective-baseline=";
        if (source.effective) {
            result += wrg::mods::MetadataFile::Utf8(source.effective->Path().c_str());
            result += " sha256=" + Sha256::Hex(source.effective->Digest());
        } else {
            result += "<absent>";
        }
        result += " layers=[";
        for (std::size_t index = 0; index < source.layers.size(); ++index) {
            if (index) {
                result += ", ";
            }
            result += source.layers[index].owner + "@" +
                      wrg::mods::MetadataFile::Utf8(source.layers[index].file->Path().c_str());
        }
        return result + "]";
    }

    static void CompositionDiagnostic(const std::string &detail) noexcept {
        const auto error = GetLastError();
        try {
            const auto message = wrg::mods::MetadataFile::Wide(detail);
            PreparationMetrics::Log(L"NDF-COMPOSITION-CONFLICT", L"admission", message.c_str());
        } catch (...) {
        }
        SetLastError(error);
    }

    static void CacheDiagnostic(const char *state, const char *reason) noexcept {
        const auto error = GetLastError();
        try {
            const auto subject = wrg::mods::MetadataFile::Wide(state);
            const auto detail = wrg::mods::MetadataFile::Wide(reason);
            PreparationMetrics::Log(L"NDF-CACHE", subject.c_str(), detail.c_str());
        } catch (...) {
        }
        SetLastError(error);
    }

    static std::optional<Digest> MemberDigest(const std::shared_ptr<const ArchiveReader> &archive,
                                              const std::string &key) {
        if (archive) {
            if (const auto found = archive->Entries().find(key); found != archive->Entries().end()) {
                return archive->MemberDigest(found->second);
            }
        }
        return std::nullopt;
    }

    static std::optional<Bytes> ReadMember(const std::shared_ptr<const ArchiveReader> &archive,
                                           const std::string &key) {
        if (archive) {
            if (const auto found = archive->Entries().find(key); found != archive->Entries().end()) {
                return archive->Read(found->second);
            }
        }
        return std::nullopt;
    }

    static std::uint64_t DecodedBytes(const std::shared_ptr<const ArchiveReader> &archive, const std::string &key) {
        if (!archive) {
            return 0;
        }
        const auto found = archive->Entries().find(key);
        if (found == archive->Entries().end()) {
            return 0;
        }
        std::array<std::uint8_t, 44> prefix{};
        auto bytes = std::span(prefix).first((std::min)(found->second.size, std::uint32_t{44}));
        archive->ReadRange(found->second, 0, bytes);
        return composition::DocumentCompression::DecodedSize(bytes, found->second.size);
    }

    static std::uint64_t WorkingBytes(const Source &source, const std::string &key) {
        std::uint64_t bytes = 64ull * 1024 * 1024 + 24 * DecodedBytes(source.pristine, key);
        if (MemberDigest(source.pristine, key) != MemberDigest(source.effective, key)) {
            bytes += 24 * DecodedBytes(source.effective, key);
        }
        for (const auto &layer : source.layers) {
            bytes += 8ull * layer.file->Length();
        }
        return bytes;
    }

    static bool Matches(const Evidence &evidence, const Source &source) {
        if (evidence.layers.size() != source.layers.size()) {
            return false;
        }
        for (std::size_t index = 0; index < source.layers.size(); ++index) {
            if (evidence.layers[index].modId != source.layers[index].owner) {
                return false;
            }
        }
        return true;
    }

    Prepared ResolveSource(const Key &key, const Source &source) const {
        const memory::PreparationHeap::Persistent persistent;
        (void)composition::PropertyValues{}.Read();
        memory::PreparationHeap::Scope heap;
        const auto prepared = ResolveDocument(key, source);
        heap.Deactivate();
        return {prepared.encoded, prepared.checksum, prepared.evidence};
    }

    Prepared ResolveDocument(const Key &key, const Source &source) const {
        const auto pristineDigest = MemberDigest(source.pristine, key.second);
        const auto effectiveDigest = MemberDigest(source.effective, key.second);
        std::vector<cache::DocumentCache::Layer> identities;
        identities.reserve(source.layers.size());
        for (const auto &layer : source.layers) {
            auto digest = layer.digest ? *layer.digest : layer.file->Digest();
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
        {
            const PreparationMetrics::Scope stage(L"delta-decode");
            for (const auto &layer : source.layers) {
                auto delta = composition::LayerDeltaReader::Decode(layer.file->Read(0, layer.file->Length()));
                if (delta.modId != layer.owner || LayerPath::Lower(LayerPath::Member(delta.path)) != key.second) {
                    throw std::runtime_error("NDF delta does not match its captured owner and member");
                }
                const bool absentStage = layer.documentDigest && layer.identityDigest &&
                                         *layer.documentDigest == Sha256::Digest(std::span<const std::uint8_t>{}) &&
                                         *layer.identityDigest == composition::StageIdentity::EmptyMapDigest();
                if (delta.format != layer.format || delta.declaredBaseline != layer.stackIdentity ||
                    (delta.format == 2 &&
                     (bool(layer.documentDigest) != bool(layer.identityDigest) ||
                      (layer.documentDigest &&
                       (absentStage ? delta.baseline.has_value() : delta.baseline != layer.documentDigest))))) {
                    throw std::runtime_error("Dependent NDF delta differs from its captured composition contract");
                }
                delta.admittedBaseline = layer.stackIdentity;
                delta.admittedIdentity = layer.identityDigest;
                deltas.push_back(std::move(delta));
            }
        }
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
        if (dependent) {
            std::map<std::string, classification::ReportPair> contributions;
            auto result = composition::StageResolver::Compose(
                std::move(pristine), ReadMember(source.effective, key.second), deltas, source.baselineOwner,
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

    std::map<Key, std::shared_ptr<Source>> _entries;
    mutable std::mutex _read;
    mutable std::list<Decoded> _decoded;
    mutable std::size_t _decodedBytes = 0;
    std::size_t _residentBytes = 0;
    Observer _observer;
    std::unique_ptr<cache::DocumentCache> _cache;
};

}
