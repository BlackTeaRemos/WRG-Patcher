#pragma once

#include "../../bootstrap/GameExecutable.h"
#include "NativeMemoryStreamContract.h"
#include "revision_131545/LoaderContract.h"
#include "revision_131545/MemoryStreamContract.h"
#include <array>
#include <cstdint>
#include <windows.h>

namespace wrg::ndf {

struct NativeBuildContract {
public:
    static constexpr uintptr_t EPIC_LOAD = 0x0068ADC0u;

    uintptr_t imageBase;
    uintptr_t loadAddress;
    std::array<uint8_t, 5> loadPrologue;
    uintptr_t classAddress;
    std::array<uint8_t, 6> classPrologue;
    NativeMemoryStreamContract stream;

    constexpr bool IsEpic() const noexcept {
        return loadAddress == EPIC_LOAD;
    }

    constexpr bool HasSharedLayout() const noexcept {
        return (loadAddress == revision_131545::LoadAddress || IsEpic())
            && imageBase == revision_131545::ImageBase;
    }

    static const NativeBuildContract* Find(HMODULE module) noexcept {
        static constexpr NativeBuildContract VERIFIED_BUILDS[] = {
            {
                .imageBase = revision_131545::ImageBase,
                .loadAddress = revision_131545::LoadAddress,
                .loadPrologue = revision_131545::LoadPrologue,
                .classAddress = revision_131545::ClassAddress,
                .classPrologue = revision_131545::ClassPrologue,
                .stream = {
                    .objectBytes = revision_131545::MemoryStreamBytes,
                    .referenceOffset = revision_131545::MemoryStreamReferenceOffset,
                    .allocateAddress = revision_131545::MemoryStreamAllocate,
                    .allocatePrologue = revision_131545::MemoryStreamAllocatePrologue,
                    .constructAddress = revision_131545::MemoryStreamConstruct,
                    .constructPrologue = revision_131545::MemoryStreamConstructPrologue,
                    .vtableAddress = revision_131545::MemoryStreamVtable,
                    .writeAddress = revision_131545::MemoryStreamWrite,
                    .writePrologue = revision_131545::MemoryStreamWritePrologue,
                    .seekAddress = revision_131545::MemoryStreamSeek,
                    .seekPrologue = revision_131545::MemoryStreamSeekPrologue,
                    .releaseAddress = revision_131545::MemoryStreamRelease,
                    .releasePrologue = revision_131545::MemoryStreamReleasePrologue,
                },
            },
            {
                .imageBase = revision_131545::ImageBase,
                .loadAddress = EPIC_LOAD,
                .loadPrologue = revision_131545::LoadPrologue,
                .classAddress = 0x006891A0u,
                .classPrologue = revision_131545::ClassPrologue,
                .stream = {
                    .objectBytes = revision_131545::MemoryStreamBytes,
                    .referenceOffset = revision_131545::MemoryStreamReferenceOffset,
                    .allocateAddress = 0x004FC7E0u,
                    .allocatePrologue = {0x56, 0xE8, 0xFA, 0x4E, 0x01, 0x00},
                    .constructAddress = 0x004F77D0u,
                    .constructPrologue = revision_131545::MemoryStreamConstructPrologue,
                    .vtableAddress = 0x01936184u,
                    .writeAddress = 0x0051E530u,
                    .writePrologue = revision_131545::MemoryStreamWritePrologue,
                    .seekAddress = 0x00519520u,
                    .seekPrologue = revision_131545::MemoryStreamSeekPrologue,
                    .releaseAddress = 0x004E69F0u,
                    .releasePrologue = revision_131545::MemoryStreamReleasePrologue,
                },
            },
            {
                .imageBase = 0x00400000u,
                .loadAddress = 0x006B9780u,
                .loadPrologue = {0x55, 0x8B, 0xEC, 0x6A, 0xFF},
                .classAddress = 0x006B7B60u,
                .classPrologue = {0x81, 0xEC, 0x04, 0x02, 0x00, 0x00},
                .stream = {
                    .objectBytes = 0x58u,
                    .referenceOffset = 0x10u,
                    .allocateAddress = 0x0052AED0u,
                    .allocatePrologue = {0x56, 0xE8, 0x9A, 0x52, 0x01, 0x00},
                    .constructAddress = 0x00525940u,
                    .constructPrologue = {0x55, 0x8B, 0xEC, 0x6A, 0xFF, 0x68},
                    .vtableAddress = 0x01963708u,
                    .writeAddress = 0x0054D3A0u,
                    .writePrologue = {0x56, 0x57, 0x8B, 0x7C, 0x24, 0x10},
                    .seekAddress = 0x005481C0u,
                    .seekPrologue = {0x8B, 0x44, 0x24, 0x04, 0x89, 0x41},
                    .releaseAddress = 0x00514950u,
                    .releasePrologue = {0x8B, 0x4C, 0x24, 0x08, 0x8A, 0x01},
                },
            },
        };
        const NativeBuildContract* match = nullptr;
        for (const auto& build : VERIFIED_BUILDS) {
            if (build.imageBase == reinterpret_cast<uintptr_t>(module)
                && NativeImageMemory::MatchesCode(module, build.loadAddress, build.loadPrologue)
                && NativeImageMemory::MatchesCode(module, build.classAddress, build.classPrologue)
                && build.stream.Matches(module)
                && (!build.IsEpic() || GameExecutable::Epic())) {
                if (match) {
                    return nullptr;
                }
                match = &build;
            }
        }
        return match;
    }
};

}
