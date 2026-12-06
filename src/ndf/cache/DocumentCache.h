#pragma once

#include "FileStore.h"
#include "../diagnostics/PreparationMetrics.h"
#include <optional>

namespace wrg::ndf::cache {

class DocumentCache final {
public:
    using Bytes = FileStore::Bytes;
    using Digest = FileStore::Digest;
    using Checksum = FileStore::Checksum;

    struct Versions {
        std::uint32_t composer;
        std::uint32_t serializer;
        std::uint32_t compression;
    };

    struct EvidenceVersion {
        std::uint32_t format;
        std::uint32_t rules;
        std::uint32_t projection;
    };

    struct Layer {
        std::string owner;
        Digest digest;
    };

    struct Entry {
        Bytes encoded;
        Checksum checksum;
        std::optional<Bytes> evidence;
    };

    explicit DocumentCache(const std::wstring& path) : _files(path) {}

    static Digest Key(std::string_view family, std::string_view member,
                      const std::optional<Digest>& pristine, const std::optional<Digest>& effective,
                      std::span<const Layer> layers, const Versions& versions) {
        if (!versions.composer || !versions.serializer || !versions.compression
            || family.empty() || member.empty() || layers.empty() || layers.size() > 32) {
            throw std::runtime_error("Invalid NDF cache input identity");
        }
        composition::ByteWriter identity;
        identity.RawText("WRG-NDF-COMPOSED-CACHE");
        identity.Word(1);
        identity.Word(versions.composer);
        identity.Word(versions.serializer);
        identity.Word(versions.compression);
        identity.Text(family);
        identity.Text(member);
        OptionalDigest(identity, pristine);
        OptionalDigest(identity, effective);
        identity.Word(composition::ByteWriter::Size(layers.size()));
        for (const auto& layer : layers) {
            identity.Text(layer.owner);
            identity.Bytes(layer.digest);
        }
        return Sha256::Digest(std::move(identity).Finish());
    }

    std::optional<Entry> Load(const Digest& key, const EvidenceVersion& version,
                              std::string* failure = nullptr) const {
        PreparationMetrics::Scope timing(L"cache-read", 0);
        try {
            auto native = _files.Read(key, 0, MAXIMUM_ENCODED_BYTES);
            Entry entry{std::move(native.bytes), native.checksum, std::nullopt};
            try {
                auto evidence = _files.Read(EvidenceKey(key, native.digest, version), 1, MAXIMUM_EVIDENCE_BYTES);
                entry.evidence = std::move(evidence.bytes);
            } catch (const std::exception& error) {
                RecordFailure(failure, error);
            }
            return entry;
        } catch (const std::exception& error) {
            RecordFailure(failure, error);
            return std::nullopt;
        }
    }

    bool Store(const Digest& key, std::span<const std::uint8_t> encoded, const Checksum& checksum,
               const EvidenceVersion& version, std::span<const std::uint8_t> evidence,
               std::string* failure = nullptr) const {
        PreparationMetrics::Scope timing(L"cache-write", encoded.size());
        try {
            if (encoded.empty() || encoded.size() > MAXIMUM_ENCODED_BYTES) {
                throw std::runtime_error("NDF cache output exceeds its residency limit");
            }
            const auto digest = _files.Write(key, 0, encoded, checksum);
            if (evidence.empty() || evidence.size() > MAXIMUM_EVIDENCE_BYTES) {
                throw std::runtime_error("NDF cache evidence exceeds its extent limit");
            }
            _files.Write(EvidenceKey(key, digest, version), 1, evidence, {});
            return true;
        } catch (const std::exception& error) {
            RecordFailure(failure, error);
            return false;
        }
    }

private:
    static constexpr std::uint32_t MAXIMUM_ENCODED_BYTES = 512u * 1024u * 1024u;
    static constexpr std::uint32_t MAXIMUM_EVIDENCE_BYTES = 16u * 1024u * 1024u;

    static void RecordFailure(std::string* failure, const std::exception& error) noexcept {
        if (!failure) { return; }
        try { *failure = error.what(); } catch (...) {}
    }

    static void OptionalDigest(composition::ByteWriter& writer, const std::optional<Digest>& digest) {
        writer.Word(digest ? 1 : 0);
        if (digest) { writer.Bytes(*digest); }
    }

    static Digest EvidenceKey(const Digest& key, const Digest& native, const EvidenceVersion& version) {
        if (!version.format || !version.rules || !version.projection) {
            throw std::runtime_error("Invalid NDF cache evidence version");
        }
        composition::ByteWriter identity;
        identity.RawText("WRG-NDF-CLASSIFICATION-CACHE");
        identity.Word(1);
        identity.Bytes(key);
        identity.Bytes(native);
        identity.Word(version.format);
        identity.Word(version.rules);
        identity.Word(version.projection);
        return Sha256::Digest(std::move(identity).Finish());
    }

    FileStore _files;
};

}
