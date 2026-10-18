#pragma once
#include "CngAlgorithm.h"
#include <array>
#include <span>
#include <string>
#include <vector>
#include <cstdint>

class Sha256 {
public:
    Sha256() : _algorithm(BCRYPT_SHA256_ALGORITHM) {
        DWORD objectLength = 0;
        DWORD returned = 0;
        if (BCryptGetProperty(_algorithm.Handle(), BCRYPT_OBJECT_LENGTH,
            reinterpret_cast<PUCHAR>(&objectLength), sizeof(objectLength), &returned, 0) < 0
            || returned != sizeof(objectLength) || objectLength > 1024 * 1024) {
            throw std::runtime_error("Cannot size the SHA-256 state");
        }
        _object.resize(objectLength);
        if (BCryptCreateHash(_algorithm.Handle(), &_hash, _object.data(), objectLength, nullptr, 0, 0) < 0) {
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
        if (bytes.size() > MAXDWORD || BCryptHashData(_hash,
            const_cast<PUCHAR>(bytes.data()), static_cast<ULONG>(bytes.size()), 0) < 0) {
            throw std::runtime_error("Cannot hash the extension data");
        }
    }
    std::array<std::uint8_t, 32> Finish() {
        std::array<std::uint8_t, 32> result{};
        if (BCryptFinishHash(_hash, result.data(), static_cast<ULONG>(result.size()), 0) < 0) {
            throw std::runtime_error("Cannot finish SHA-256");
        }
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
    CngAlgorithm _algorithm;
    BCRYPT_HASH_HANDLE _hash = nullptr;
    std::vector<std::uint8_t> _object;
};
