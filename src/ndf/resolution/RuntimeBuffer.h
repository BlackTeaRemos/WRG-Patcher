#pragma once

#include "ndf/RuntimeApi.h"
#include <cstring>
#include <cstdint>
#include <span>
#include <string_view>
#include <windows.h>

namespace wrg::ndf {

class RuntimeBuffer final {
public:
    static int Write(WrgNdfBuffer& output, int status, std::span<const std::uint8_t> bytes) noexcept {
        if (!bytes.empty()) {
            auto memory = static_cast<std::uint8_t*>(HeapAlloc(GetProcessHeap(), 0, bytes.size()));
            if (!memory) {
                return WRG_NDF_ERROR;
            }
            std::memcpy(memory, bytes.data(), bytes.size());
            output = {memory, bytes.size()};
        }
        return status;
    }

    static int Error(WrgNdfBuffer& output, std::string_view text) noexcept {
        return Write(output, WRG_NDF_ERROR,
            {reinterpret_cast<const std::uint8_t*>(text.data()), text.size()});
    }

    static void Release(WrgNdfBuffer buffer) noexcept {
        if (buffer.data) {
            HeapFree(GetProcessHeap(), 0, buffer.data);
        }
    }
};

}
