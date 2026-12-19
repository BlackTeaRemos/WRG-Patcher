#pragma once

#include "ArchiveFile.h"
#include "ArchiveDigest.h"
#include "LayerPath.h"
#include "../../diagnostics/PreparationMetrics.h"
#include <set>
#include "../../composition/model/LayerDelta.h"

namespace wrg::ndf {

class ArchiveReader final {
public:
    struct Entry {
        std::string name;
        std::uint32_t offset;
        std::uint32_t size;
        std::array<std::uint8_t, 16> checksum;
    };

    ArchiveReader(const std::wstring &path, const LockedPath &root) : _file(path) {
        _file.RequireInside(root);
        auto header = _file.Read(0, 65);
        auto word = [&](std::size_t offset) {
            return composition::ByteReader(std::span<const std::uint8_t>(header).subspan(offset)).Word();
        };
        if (composition::ByteReader(header).Text(4) != "edat" || word(4) != 2) {
            throw std::runtime_error("Expected a Wargame Red Dragon EDAT v2 carrier");
        }
        const auto dictionaryOffset = word(25);
        const auto dictionarySize = word(29);
        _data = word(33);
        _dataSize = word(37);
        _sector = word(45);
        if (!_sector || (_sector & (_sector - 1)) || (dictionarySize && dictionarySize < 10) ||
            dictionarySize > 64u * 1024u * 1024u || dictionaryOffset < header.size() || dictionaryOffset > _data ||
            dictionarySize > _data - dictionaryOffset || _data > _file.Length() || _dataSize > _file.Length() - _data) {
            throw std::runtime_error("Invalid native archive header");
        }
        auto dictionary = _file.Read(dictionaryOffset, dictionarySize);
        const auto checksum = ArchiveDigest(dictionary);
        if (!std::equal(checksum.begin(), checksum.end(), header.begin() + 49)) {
            throw std::runtime_error("Invalid native archive dictionary checksum");
        }
        if (dictionary.empty()) {
            if (_dataSize != 0) {
                throw std::runtime_error("Empty native dictionary has a nonempty data extent");
            }
            _digest = Admit();
            return;
        }
        if (composition::ByteReader(dictionary).Word() != 10) {
            throw std::runtime_error("Invalid native archive dictionary preamble");
        }
        ReadEntries(std::span<const std::uint8_t>(dictionary).subspan(10), {}, 0);
        _digest = Admit();
    }

    const std::wstring &Path() const noexcept { return _file.Path(); }
    std::uint32_t Sector() const { return _sector; }
    const std::map<std::string, Entry> &Entries() const { return _entries; }
    composition::LayerDelta::Digest Digest() const { return _digest; }
    composition::LayerDelta::Digest MemberDigest(const Entry &entry) const {
        return _memberDigests.at({entry.offset, entry.size});
    }

    bool IsNdf(const std::string &key, const Entry &entry) const {
        if (key.ends_with(".ndfbin")) {
            return true;
        }
        return _ndfExtents.contains({entry.offset, entry.size});
    }

    void RequireAssetOnly() const {
        for (const auto &[key, entry] : _entries) {
            if (IsNdf(key, entry)) {
                throw std::runtime_error("Layered carrier contains an undeclared NDF payload: " + entry.name);
            }
        }
    }

    void ReadRange(const Entry &entry, std::uint32_t offset, std::span<std::uint8_t> output) const {
        if (offset > entry.size || output.size() > entry.size - offset) {
            throw std::runtime_error("Native member read is outside its extent");
        }
        _file.ReadInto(_data + entry.offset + offset, output);
    }

    std::vector<std::uint8_t> Read(const Entry &entry) const {
        std::vector<std::uint8_t> bytes(entry.size);
        ReadRange(entry, 0, bytes);
        return bytes;
    }

private:
    composition::LayerDelta::Digest Admit() {
        const PreparationMetrics::Scope stage(L"archive-admission", _file.Length());
        std::map<std::pair<std::uint32_t, std::uint32_t>, const Entry *> extents;
        for (const auto &[key, entry] : _entries) {
            const auto [found, added] = extents.emplace(std::make_pair(entry.offset, entry.size), &entry);
            if (!added && found->second->checksum != entry.checksum) {
                throw std::runtime_error("Conflicting checksums for one native member extent");
            }
        }
        Sha256 whole;
        std::vector<std::uint8_t> buffer((std::min)(_file.Length(), 1024u * 1024u));
        std::uint32_t cursor = 0;
        const auto stream = [&](std::uint32_t start, std::uint32_t end, ArchiveMd5 *member, Sha256 *content,
                                bool *ndf = nullptr) {
            while (start < end) {
                const auto count = (std::min)(end - start, static_cast<std::uint32_t>(buffer.size()));
                auto bytes = std::span(buffer).first(count);
                _file.ReadInto(start, bytes);
                if (ndf) {
                    *ndf = bytes.size() >= 12 && std::equal(bytes.begin(), bytes.begin() + 4, "EUG0") &&
                           std::equal(bytes.begin() + 8, bytes.begin() + 12, "CNDF");
                    ndf = nullptr;
                }
                if (member) {
                    member->Update(bytes);
                }
                if (content) {
                    content->Update(bytes);
                }
                const auto next = start + count;
                if (next > cursor) {
                    whole.Update(bytes.subspan(cursor > start ? cursor - start : 0));
                    cursor = next;
                }
                start = next;
            }
        };
        for (const auto &[extent, entry] : extents) {
            const auto start = _data + extent.first;
            const auto end = start + extent.second;
            if (cursor < start) {
                stream(cursor, start, nullptr, nullptr);
            }
            ArchiveMd5 member;
            Sha256 content;
            bool ndf = false;
            stream(start, end, &member, &content, &ndf);
            if (ndf) {
                _ndfExtents.insert(extent);
            }
            _memberDigests.emplace(extent, content.Finish());
            if (member.Finish() != entry->checksum) {
                throw std::runtime_error("Native archive payload checksum mismatch: " + entry->name);
            }
        }
        stream(cursor, _file.Length(), nullptr, nullptr);
        return whole.Finish();
    }

    static std::string Name(composition::ByteReader &reader, std::span<const std::uint8_t> bytes) {
        auto end = std::find(bytes.begin(), bytes.end(), 0);
        if (end == bytes.end()) {
            throw std::runtime_error("Unterminated native archive name");
        }
        auto length = static_cast<std::size_t>(end - bytes.begin());
        auto name = reader.Text(length);
        reader.Read(2 - (length % 2));
        return name;
    }

    void ReadEntries(std::span<const std::uint8_t> bytes, const std::string &prefix, unsigned depth) {
        if (depth > 128) {
            throw std::runtime_error("Native archive dictionary nesting is excessive");
        }
        while (!bytes.empty()) {
            composition::ByteReader reader(bytes);
            auto pathSize = reader.Word();
            auto entrySize = reader.Word();
            auto length = entrySize ? entrySize : bytes.size();
            if (length < 8 || length > bytes.size()) {
                throw std::runtime_error("Invalid native archive dictionary extent");
            }
            auto content = bytes.subspan(8, length - 8);
            composition::ByteReader fields(content);
            if (pathSize) {
                auto name = Name(fields, content);
                if (pathSize != 8 + fields.Position() || prefix.size() + name.size() > 4096) {
                    throw std::runtime_error("Invalid native archive dictionary branch");
                }
                ReadEntries(content.subspan(fields.Position()), prefix + name, depth + 1);
            } else {
                Entry entry{};
                entry.offset = fields.Word();
                if (fields.Word() != 0) {
                    throw std::runtime_error("Native member offset exceeds the supported 32-bit archive extent");
                }
                entry.size = fields.Word();
                if (fields.Word() != 0) {
                    throw std::runtime_error("Invalid native member size padding");
                }
                auto checksum = fields.Read(16);
                std::copy(checksum.begin(), checksum.end(), entry.checksum.begin());
                entry.name = LayerPath::Member(prefix + Name(fields, content.subspan(fields.Position())));
                const auto key = LayerPath::Lower(entry.name);
                if (entry.offset > _dataSize || entry.size > _dataSize - entry.offset ||
                    !_entries.emplace(key, std::move(entry)).second) {
                    throw std::runtime_error("Invalid or duplicate native archive payload");
                }
            }
            bytes = bytes.subspan(length);
        }
    }

    ArchiveFile _file;
    std::set<std::pair<std::uint32_t, std::uint32_t>> _ndfExtents;
    std::uint32_t _data = 0;
    std::uint32_t _dataSize = 0;
    std::uint32_t _sector = 0;
    std::map<std::string, Entry> _entries;
    composition::LayerDelta::Digest _digest{};
    std::map<std::pair<std::uint32_t, std::uint32_t>, composition::LayerDelta::Digest> _memberDigests;
};

}
