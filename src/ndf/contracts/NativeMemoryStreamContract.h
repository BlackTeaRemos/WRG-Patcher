#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include "NativeImageMemory.h"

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

    bool Matches(HMODULE module) const noexcept {
        static_assert(sizeof(uintptr_t) == 4);
        std::array<uintptr_t, 8> vtable{};
        return NativeImageMemory::MatchesCode(module, allocateAddress, allocatePrologue)
            && NativeImageMemory::MatchesCode(module, constructAddress, constructPrologue)
            && NativeImageMemory::MatchesCode(module, writeAddress, writePrologue)
            && NativeImageMemory::MatchesCode(module, seekAddress, seekPrologue)
            && NativeImageMemory::MatchesCode(module, releaseAddress, releasePrologue)
            && NativeImageMemory::Read(module, vtableAddress, vtable, false)
            && vtable[4] == seekAddress && vtable[7] == writeAddress;
    }
};

}
