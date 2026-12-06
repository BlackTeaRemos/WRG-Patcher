#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

namespace wrg::ndf {

struct NativeMemoryStreamContract {
public:
    uint32_t objectBytes;
    std::size_t referenceOffset;
    uintptr_t allocateAddress;
    std::array<uint8_t, 6> allocatePrologue;
    uintptr_t constructAddress;
    std::array<uint8_t, 6> constructPrologue;
    uintptr_t vtableAddress;
    uintptr_t writeAddress;
    std::array<uint8_t, 6> writePrologue;
    uintptr_t seekAddress;
    std::array<uint8_t, 6> seekPrologue;
    uintptr_t releaseAddress;
    std::array<uint8_t, 6> releasePrologue;
};

}
