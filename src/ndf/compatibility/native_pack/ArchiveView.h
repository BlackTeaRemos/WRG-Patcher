#pragma once

#include "ArchiveReader.h"
#include "VirtualFile.h"
#include "DictionaryBuilder.h"
#include "../../diagnostics/PreparationMetrics.h"
#include "../../composition/wire/ByteWriter.h"
#include <functional>
#include <map>
#include <optional>

namespace wrg::ndf {

class VirtualDocumentStorage final {
public:
    using Bytes = VirtualFile::Bytes;
    struct Document {
        Bytes bytes;
        std::array<std::uint8_t, 16> checksum;
    };

    std::shared_ptr<const Document> Admit(std::function<Bytes()> resolve,
                                          const std::optional<std::array<std::uint8_t, 16>> &preparedChecksum = {},
                                          bool allowEmpty = false) {
        auto bytes = resolve();
        if (bytes.empty() && !allowEmpty) {
            throw std::runtime_error("Composed NDF member is empty");
        }
        if (bytes.size() > MAXIMUM_RESIDENT_BYTES - _bytes) {
            throw std::runtime_error("Composed members exceed the 512 MiB session residency budget");
        }
        const auto checksum = preparedChecksum ? *preparedChecksum : ArchiveDigest(bytes);
        if (bytes.capacity() > MAXIMUM_RESIDENT_BYTES - _bytes) {
            Bytes compact(bytes.begin(), bytes.end());
            bytes.swap(compact);
        }
        if (bytes.capacity() > MAXIMUM_RESIDENT_BYTES - _bytes) {
            throw std::runtime_error("Changed NDF allocation exceeds the session residency budget");
        }
        auto document = std::make_shared<const Document>(Document{std::move(bytes), checksum});
        _bytes += document->bytes.capacity();
        return document;
    }

private:
    static constexpr std::size_t MAXIMUM_RESIDENT_BYTES = 512u * 1024u * 1024u;
    std::size_t _bytes = 0;
};

class ArchiveView final : public VirtualFile {
public:
    struct Asset {
        std::string name;
        std::shared_ptr<const ArchiveReader> archive;
        const ArchiveReader::Entry *entry = nullptr;
        std::function<Bytes()> document;
        std::function<void(const std::shared_ptr<const VirtualDocumentStorage::Document> &)> publish;
        std::optional<std::array<std::uint8_t, 16>> checksum;
        std::shared_ptr<const VirtualDocumentStorage::Document> resource;
    };

    static std::shared_ptr<const ArchiveView> Build(std::uint32_t sector, const std::map<std::string, Asset> &entries,
                                                    VirtualDocumentStorage &storage) {
        if (!sector || (sector & (sector - 1))) {
            throw std::runtime_error("Invalid virtual archive layout");
        }
        const PreparationMetrics::Scope stage(L"archive-layout");
        auto view = std::shared_ptr<ArchiveView>(new ArchiveView());
        std::vector<DictionaryBuilder::Member> placements;
        placements.reserve(entries.size());
        view->_segments.reserve(entries.size());
        using Extent = std::pair<std::uint32_t, std::uint32_t>;
        std::map<const ArchiveReader *, std::map<Extent, std::uint32_t>> aliases;
        std::uint64_t cursor = 0;
        for (const auto &[key, asset] : entries) {
            if (asset.name.empty() || asset.name.size() > 1024 ||
                (static_cast<int>(bool(asset.document)) + static_cast<int>(bool(asset.entry)) +
                 static_cast<int>(bool(asset.resource))) != 1 ||
                (asset.entry && !asset.archive)) {
                throw std::runtime_error("Invalid virtual archive asset source");
            }
            Segment segment;
            segment.offset = Size(cursor);
            std::array<std::uint8_t, 16> checksum{};
            if (asset.resource) {
                segment.document = asset.resource;
                segment.length = composition::ByteWriter::Size(segment.document->bytes.size());
                checksum = segment.document->checksum;
            } else if (asset.document) {
                segment.document = storage.Admit(asset.document, asset.checksum);
                if (asset.publish) {
                    asset.publish(segment.document);
                }
                segment.length = composition::ByteWriter::Size(segment.document->bytes.size());
                checksum = segment.document->checksum;
            } else {
                segment.archive = asset.archive;
                segment.entry = asset.entry;
                segment.length = asset.entry->size;
                checksum = asset.entry->checksum;
                // Reuse only admitted source extents
                const Extent extent{asset.entry->offset, asset.entry->size};
                const auto [found, inserted] = aliases[asset.archive.get()].emplace(extent, segment.offset);
                if (!inserted) {
                    placements.push_back({asset.name, found->second, segment.length, checksum});
                    continue;
                }
            }
            placements.push_back({asset.name, segment.offset, segment.length, checksum});
            if (segment.length) {
                view->_segments.push_back(std::move(segment));
            }
            cursor += Align(placements.back().length, sector);
            Size(cursor + sector);
        }

        auto bytes = DictionaryBuilder::Build(placements);
        if (bytes.size() > 64u * 1024u * 1024u) {
            throw std::runtime_error("Virtual archive dictionary exceeds the native limit");
        }

        constexpr std::uint32_t DICTIONARY_OFFSET = 1037;
        const auto dataOffset = Size(Align(DICTIONARY_OFFSET + static_cast<std::uint64_t>(bytes.size()), sector));
        const auto dataSize = placements.empty() ? 0u : Size(cursor + sector);
        view->_length = Size(static_cast<std::uint64_t>(dataOffset) + dataSize);
        for (auto &segment : view->_segments) {
            segment.offset = Size(static_cast<std::uint64_t>(dataOffset) + segment.offset);
        }
        view->_metadata.resize(DICTIONARY_OFFSET);
        auto &header = view->_metadata;
        std::copy_n("edat", 4, header.begin());
        composition::ByteWriter::SetWord(header, 4, 2);
        composition::ByteWriter::SetWord(header, 25, DICTIONARY_OFFSET);
        composition::ByteWriter::SetWord(header, 29, composition::ByteWriter::Size(bytes.size()));
        composition::ByteWriter::SetWord(header, 33, dataOffset);
        composition::ByteWriter::SetWord(header, 37, dataSize);
        composition::ByteWriter::SetWord(header, 45, sector);
        const auto digest = ArchiveDigest(bytes);
        std::copy(digest.begin(), digest.end(), header.begin() + 49);
        header.insert(header.end(), bytes.begin(), bytes.end());
        return view;
    }

    std::uint32_t Length() const noexcept override { return _length; }

    void Read(std::uint32_t offset, std::span<std::uint8_t> output) const override {
        if (offset > _length || output.size() > _length - offset) {
            throw std::runtime_error("Virtual archive read exceeds the native extent");
        }
        if (offset < _metadata.size() && !output.empty()) {
            const auto count = (std::min)(output.size(), _metadata.size() - offset);
            std::copy_n(_metadata.data() + offset, count, output.data());
            offset += static_cast<std::uint32_t>(count);
            output = output.subspan(count);
        }
        auto segment = std::lower_bound(
            _segments.begin(), _segments.end(), offset, [](const Segment &member, std::uint32_t position) {
                return static_cast<std::uint64_t>(member.offset) + member.length <= position;
            });
        while (!output.empty()) {
            std::size_t count;
            if (segment == _segments.end() || offset < segment->offset) {
                count = segment == _segments.end()
                            ? output.size()
                            : (std::min)(output.size(), static_cast<std::size_t>(segment->offset - offset));
                std::fill_n(output.data(), count, std::uint8_t{0});
            } else {
                const auto inner = offset - segment->offset;
                count = (std::min)(output.size(), static_cast<std::size_t>(segment->length - inner));
                if (segment->document) {
                    std::copy_n(segment->document->bytes.data() + inner, count, output.data());
                } else {
                    segment->archive->ReadRange(*segment->entry, inner, output.first(count));
                }
                if (count == segment->length - inner) {
                    ++segment;
                }
            }
            offset += static_cast<std::uint32_t>(count);
            output = output.subspan(count);
        }
    }

private:
    struct Segment {
        std::uint32_t offset = 0;
        std::uint32_t length = 0;
        std::shared_ptr<const ArchiveReader> archive;
        const ArchiveReader::Entry *entry = nullptr;
        std::shared_ptr<const VirtualDocumentStorage::Document> document;
    };

    ArchiveView() = default;

    std::vector<Segment> _segments;
    Bytes _metadata;
    std::uint32_t _length = 0;

    static std::uint32_t Size(std::uint64_t size) {
        if (size > UINT32_MAX) {
            throw std::runtime_error("Composed native archive exceeds 32-bit extent");
        }
        return static_cast<std::uint32_t>(size);
    }

    static std::uint64_t Align(std::uint64_t size, std::uint32_t sector) {
        return (size + sector - 1) & ~(static_cast<std::uint64_t>(sector) - 1);
    }
};

}
