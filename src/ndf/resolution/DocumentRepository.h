#pragma once

#include "../cache/DocumentCache.h"
#include <array>
#include <span>
#include "../compatibility/native_pack/ArchiveReader.h"
#include "../composition/DocumentResolver.h"
#include "../composition/StageResolver.h"
#include "../composition/wire/DocumentSnapshot.h"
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
    static constexpr std::uint32_t MAXIMUM_LAYER_BYTES = 512u * 1024u * 1024u;

    struct LayerSource {
        std::shared_ptr<const ArchiveFile> archive;
        std::string owner;
        std::uint32_t offset = 0;
        std::uint32_t payloadSize = 0;
        std::uint32_t provenanceSize = 0;
        std::uint32_t format = 1;
        std::optional<cache::DocumentCache::Digest> stackIdentity;
        std::optional<cache::DocumentCache::Digest> documentDigest;
        std::optional<cache::DocumentCache::Digest> identityDigest;
    };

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
            const auto size = static_cast<std::uint64_t>(layer.payloadSize) + layer.provenanceSize;
            if (!layer.archive || !layer.payloadSize || !layer.provenanceSize || layer.owner.empty() ||
                layer.offset + size > layer.archive->Length()) {
                throw std::runtime_error("Invalid captured NDAF record");
            }
            extent += size;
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

    void Prepare(const std::string &family);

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
    static constexpr cache::DocumentCache::Versions CACHE_VERSIONS{6, 7, 1};

    struct Prepared {
        Bytes encoded;
        std::array<std::uint8_t, 16> checksum{};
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
                      wrg::mods::MetadataFile::Utf8(source.layers[index].archive->Path().c_str());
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

    static std::uint64_t DecodedBytes(const std::shared_ptr<const ArchiveReader> &archive, const std::string &key);
    static std::uint64_t WorkingBytes(const Source &source, const std::string &key);

    Prepared ResolveSource(const Key &key, const Source &source) const {
        const memory::PreparationHeap::Persistent persistent;
        (void)composition::PropertyValues{}.Read();
        memory::PreparationHeap::Scope heap;
        const auto prepared = ResolveDocument(key, source);
        heap.Deactivate();
        return {prepared.encoded, prepared.checksum};
    }

    Prepared ResolveDocument(const Key &key, const Source &source) const;

    std::map<Key, std::shared_ptr<Source>> _entries;
    mutable std::mutex _read;
    mutable std::list<Decoded> _decoded;
    mutable std::size_t _decodedBytes = 0;
    std::size_t _residentBytes = 0;
    std::unique_ptr<cache::DocumentCache> _cache;
};

}

#include "PrepareDocuments.h"
#include "ResolveDocument.h"
