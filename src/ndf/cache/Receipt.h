#pragma once

#include "../../extensions/trust/Sha256.h"
#include <windows.h>
#include <wincrypt.h>
#include <memory>
#include <span>
#include <stdexcept>
#include <vector>

#pragma comment(lib, "crypt32.lib")

namespace wrg::ndf::cache {

class Receipt final {
public:
    using Bytes = std::vector<std::uint8_t>;
    static constexpr std::size_t MAXIMUM_BYTES = 16u * 1024u;

    static Bytes Protect(std::span<const std::uint8_t> bytes) {
        return Transform(bytes, true);
    }

    static Bytes Unprotect(std::span<const std::uint8_t> bytes) {
        return Transform(bytes, false);
    }

private:
    struct LocalBytes {
        void operator()(BYTE* bytes) const noexcept {
            if (bytes) { LocalFree(bytes); }
        }
    };

    static Bytes Transform(std::span<const std::uint8_t> bytes, bool protect) {
        if (bytes.empty() || bytes.size() > MAXIMUM_BYTES) {
            throw std::runtime_error("Invalid NDF cache receipt extent");
        }
        DATA_BLOB input{static_cast<DWORD>(bytes.size()), const_cast<BYTE*>(bytes.data())};
        constexpr char ENTROPY_DOMAIN[] = "WRG-NDF-CACHE-LOCAL-V1";
        DATA_BLOB entropy{sizeof(ENTROPY_DOMAIN) - 1,
            reinterpret_cast<BYTE*>(const_cast<char*>(ENTROPY_DOMAIN))};
        DATA_BLOB output{};
        const auto succeeded = protect
            ? CryptProtectData(&input, L"WRG NDF cache receipt", &entropy,
                nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &output)
            : CryptUnprotectData(&input, nullptr, &entropy,
                nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &output);
        const std::unique_ptr<BYTE, LocalBytes> owner(output.pbData);
        if (!succeeded || !output.pbData || !output.cbData || output.cbData > MAXIMUM_BYTES) {
            throw std::runtime_error("Cannot authenticate NDF cache receipt");
        }
        return {output.pbData, output.pbData + output.cbData};
    }
};

}
