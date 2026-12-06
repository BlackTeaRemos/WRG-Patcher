#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <map>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include "../../ndf/compatibility/native_pack/ArchiveReader.h"

namespace wrg::video {

class VideoDictionaryAliases final {
public:
    static constexpr std::size_t KEY_BYTES = 16;
    static constexpr std::size_t ENTRY_BYTES = 28;

    explicit VideoDictionaryAliases(const std::wstring& gameDirectory) {
        const auto stockDirectory = gameDirectory + L"\\Data\\WarGame\\PC";
        const LockedPath stockRoot(stockDirectory, true);
        const ndf::ArchiveReader legacy(stockDirectory + L"\\48574\\ZZ_Win.dat", stockRoot);
        const ndf::ArchiveReader current(stockDirectory + L"\\131544\\213716\\ZZ_Win.dat", stockRoot);
        Sha256 stockCatalogues;
        for (const auto* member : STOCK_DICTIONARIES) {
            const auto oldBytes = __ReadMember(legacy, member);
            const auto newBytes = __ReadMember(current, member);
            stockCatalogues.Update(oldBytes);
            stockCatalogues.Update(newBytes);
            __AddAliases(oldBytes, newBytes);
        }
        if (Sha256::Hex(stockCatalogues.Finish()) != STOCK_DICTIONARY_SHA256) {
            throw std::runtime_error("Pinned video compatibility requires the stock 213716 video dictionaries");
        }
    }

    void UseLegacyKeyIfNeeded(std::span<std::uint8_t, KEY_BYTES> requested,
                              std::span<const std::uint8_t> entries) const noexcept {
        Key requestedKey{};
        std::memcpy(requestedKey.data(), requested.data(), KEY_BYTES);
        const auto alias = _aliases.find(requestedKey);
        if (alias == _aliases.end()) {
            return;
        }

        bool legacyKeyPresent = false;
        const auto entryCount = entries.size() / ENTRY_BYTES;
        for (std::size_t entryIndex = 0; entryIndex < entryCount; ++entryIndex) {
            const auto* entry = entries.data() + entryIndex * ENTRY_BYTES;
            if (std::memcmp(entry, requestedKey.data(), KEY_BYTES) == 0) {
                return;
            }
            legacyKeyPresent |= std::memcmp(entry, alias->second.data(), KEY_BYTES) == 0;
        }
        if (legacyKeyPresent) {
            std::memcpy(requested.data(), alias->second.data(), KEY_BYTES);
        }
    }

private:
    using Key = std::array<std::uint8_t, KEY_BYTES>;

    static constexpr std::array STOCK_DICTIONARIES{
        "pc\\video\\interface\\videomappack.dic",
        "pc\\video\\interface\\videooutgameparplatform.dic",
        "pc\\video\\map\\scenario\\videotexturedico.dic",
        "pc\\video\\outgame\\logosdicoparplatform.dic"
    };
    static constexpr std::string_view STOCK_DICTIONARY_SHA256 =
        "6E1D907D33AD93F422A18CB2D979449AABAF4F75D2B0864280DC336BA3F7AD08";

    static std::vector<std::uint8_t> __ReadMember(const ndf::ArchiveReader& archive, const char* member) {
        const auto entry = archive.Entries().find(member);
        if (entry == archive.Entries().end() || entry->second.size > 4096) {
            throw std::runtime_error(std::string("Missing or oversized stock video dictionary: ") + member);
        }
        return archive.Read(entry->second);
    }

    static std::size_t __ReadHeader(ndf::composition::ByteReader& reader) {
        if (reader.Text(4) != "DICV" || reader.Word() != 1) {
            throw std::runtime_error("Unsupported stock video dictionary layout");
        }
        return reader.Count(ENTRY_BYTES);
    }

    void __AddAliases(std::span<const std::uint8_t> oldBytes, std::span<const std::uint8_t> newBytes) {
        ndf::composition::ByteReader legacy(oldBytes);
        ndf::composition::ByteReader current(newBytes);
        const auto count = __ReadHeader(legacy);
        if (__ReadHeader(current) != count) {
            throw std::runtime_error("Stock video dictionaries have different entry counts");
        }
        for (std::size_t entryIndex = 0; entryIndex < count; ++entryIndex) {
            Key legacyKey{};
            Key currentKey{};
            const auto oldEntry = legacy.Read(ENTRY_BYTES);
            const auto newEntry = current.Read(ENTRY_BYTES);
            std::memcpy(legacyKey.data(), oldEntry.data(), KEY_BYTES);
            std::memcpy(currentKey.data(), newEntry.data(), KEY_BYTES);
            if (std::memcmp(oldEntry.data() + KEY_BYTES, newEntry.data() + KEY_BYTES,
                ENTRY_BYTES - KEY_BYTES) != 0 || !_aliases.emplace(currentKey, legacyKey).second) {
                throw std::runtime_error("Stock video dictionary entries cannot be paired");
            }
        }
        legacy.Finish();
        current.Finish();
    }

    std::map<Key, Key> _aliases;
};

}
