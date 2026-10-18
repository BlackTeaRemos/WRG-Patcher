#pragma once
#include <windows.h>
#include <bcrypt.h>
#include <stdexcept>
#pragma comment(lib, "bcrypt.lib")

class CngAlgorithm {
public:
    explicit CngAlgorithm(const wchar_t* algorithm) {
        if (BCryptOpenAlgorithmProvider(&_handle, algorithm, nullptr, 0) < 0) {
            throw std::runtime_error("Cannot open the cryptographic provider");
        }
    }
    ~CngAlgorithm() {
        if (_handle) {
            BCryptCloseAlgorithmProvider(_handle, 0);
        }
    }
    CngAlgorithm(const CngAlgorithm&) = delete;
    CngAlgorithm& operator=(const CngAlgorithm&) = delete;
    BCRYPT_ALG_HANDLE Handle() const {
        return _handle;
    }

private:
    BCRYPT_ALG_HANDLE _handle = nullptr;
};
