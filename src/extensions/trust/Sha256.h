#pragma once

#include "CngAlgorithm.h"
#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <span>
#include <string>
#include <vector>

class Sha256 {
public:
    Sha256() {
        const auto& provider = Algorithm();
        _object.resize(provider.ObjectLength());
        if (BCryptCreateHash(provider.Handle(), &_hash, _object.data(),
            provider.ObjectLength(), nullptr, 0, 0) < 0) {
            throw std::runtime_error("Cannot create SHA-256 state");
        }
    }

    ~Sha256() {
        if (_hash) {
            BCryptDestroyHash(_hash);
        }
    }

    Sha256(const Sha256&) = delete;
    Sha256& operator=(const Sha256&) = delete;

    void Update(std::span<const std::uint8_t> bytes) {
        if (_finished || bytes.size() > MAXDWORD) {
            throw std::runtime_error("Cannot hash the extension data");
        }
        if (_used) {
            const auto count = (std::min)(bytes.size(), BUFFER_SIZE - _used);
            if (count) { std::memcpy(_buffer.data() + _used, bytes.data(), count); }
            _used += count;
            bytes = bytes.subspan(count);
            if (_used == BUFFER_SIZE) { Flush(); }
        }
        if (bytes.size() >= BUFFER_SIZE) {
            HashData(bytes);
        } else if (!bytes.empty()) {
            if (_buffer.empty()) { _buffer.resize(BUFFER_SIZE); }
            std::memcpy(_buffer.data() + _used, bytes.data(), bytes.size());
            _used += bytes.size();
        }
    }

    std::array<std::uint8_t, 32> Finish() {
        if (_finished) { throw std::runtime_error("Cannot finish SHA-256"); }
        Flush();
        std::array<std::uint8_t, 32> result{};
        if (BCryptFinishHash(_hash, result.data(), static_cast<ULONG>(result.size()), 0) < 0) {
            throw std::runtime_error("Cannot finish SHA-256");
        }
        _finished = true;
        return result;
    }

    static std::array<std::uint8_t, 32> Digest(std::span<const std::uint8_t> bytes) {
        Sha256 hash;
        hash.Update(bytes);
        return hash.Finish();
    }

    static std::string Hex(std::span<const std::uint8_t> bytes) {
        static constexpr char DIGITS[] = "0123456789ABCDEF";
        std::string result;
        result.reserve(bytes.size() * 2);
        for (std::uint8_t value : bytes) {
            result.push_back(DIGITS[value >> 4]);
            result.push_back(DIGITS[value & 15]);
        }
        return result;
    }

private:
    class Provider final {
    public:
        Provider() : _algorithm(BCRYPT_SHA256_ALGORITHM) {
            DWORD returned = 0;
            if (BCryptGetProperty(_algorithm.Handle(), BCRYPT_OBJECT_LENGTH,
                reinterpret_cast<PUCHAR>(&_objectLength), sizeof(_objectLength), &returned, 0) < 0
                || returned != sizeof(_objectLength) || _objectLength > 1024 * 1024) {
                throw std::runtime_error("Cannot size the SHA-256 state");
            }
        }

        BCRYPT_ALG_HANDLE Handle() const { return _algorithm.Handle(); }
        DWORD ObjectLength() const { return _objectLength; }

    private:
        CngAlgorithm _algorithm;
        DWORD _objectLength = 0;
    };

    static const Provider& Algorithm() {
        static const Provider provider;
        return provider;
    }

    void HashData(std::span<const std::uint8_t> bytes) {
        if (BCryptHashData(_hash, const_cast<PUCHAR>(bytes.data()), static_cast<ULONG>(bytes.size()), 0) < 0) {
            throw std::runtime_error("Cannot hash the extension data");
        }
    }

    void Flush() {
        if (_used) {
            HashData({_buffer.data(), _used});
            _used = 0;
        }
    }

    static constexpr std::size_t BUFFER_SIZE = 64 * 1024;
    BCRYPT_HASH_HANDLE _hash = nullptr;
    std::vector<std::uint8_t> _object;
    std::vector<std::uint8_t> _buffer;
    std::size_t _used = 0;
    bool _finished = false;
};
