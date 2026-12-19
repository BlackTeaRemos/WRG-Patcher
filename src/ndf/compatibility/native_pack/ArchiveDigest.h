#pragma once

#include "../../../extensions/trust/CngAlgorithm.h"
#include <array>
#include <span>
#include <cstdint>
#include <vector>

namespace wrg::ndf {

class ArchiveMd5 final {
public:
    ArchiveMd5() {
        static const CngAlgorithm algorithm(BCRYPT_MD5_ALGORITHM);
        DWORD size = 0, returned = 0;
        if (BCryptGetProperty(algorithm.Handle(), BCRYPT_OBJECT_LENGTH,
                reinterpret_cast<PUCHAR>(&size), sizeof(size), &returned, 0) < 0
            || returned != sizeof(size) || size > 1024u * 1024u) {
            throw std::runtime_error("Cannot size native member checksum state");
        }
        _state.resize(size);
        if (BCryptCreateHash(algorithm.Handle(), &_hash, _state.data(), size,
                nullptr, 0, 0) < 0) {
            throw std::runtime_error("Cannot initialize native member checksum");
        }
    }
    ~ArchiveMd5() {
        if (_hash) { BCryptDestroyHash(_hash); }
    }
    ArchiveMd5(const ArchiveMd5&) = delete;
    ArchiveMd5& operator=(const ArchiveMd5&) = delete;

    void Update(std::span<const std::uint8_t> bytes) {
        if (!bytes.empty() && (bytes.size() > MAXDWORD ||
            BCryptHashData(_hash, const_cast<PUCHAR>(bytes.data()),
                static_cast<ULONG>(bytes.size()), 0) < 0)) {
            throw std::runtime_error("Cannot update native member checksum");
        }
    }
    std::array<std::uint8_t, 16> Finish() {
        std::array<std::uint8_t, 16> result{};
        if (BCryptFinishHash(_hash, result.data(), static_cast<ULONG>(result.size()), 0) < 0) {
            throw std::runtime_error("Cannot finish native member checksum");
        }
        return result;
    }

private:
    BCRYPT_HASH_HANDLE _hash = nullptr;
    std::vector<std::uint8_t> _state;
};

inline std::array<std::uint8_t, 16> ArchiveDigest(std::span<const std::uint8_t> bytes) {
    static const CngAlgorithm algorithm(BCRYPT_MD5_ALGORITHM);
    std::array<std::uint8_t, 16> result{};
    static std::uint8_t empty = 0;
    if (BCryptHash(algorithm.Handle(), nullptr, 0, bytes.empty() ? &empty : const_cast<PUCHAR>(bytes.data()),
        static_cast<ULONG>(bytes.size()), result.data(), static_cast<ULONG>(result.size())) < 0) {
        throw std::runtime_error("Cannot calculate native archive MD5");
    }
    return result;
}

}
