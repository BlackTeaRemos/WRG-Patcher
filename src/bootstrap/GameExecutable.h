#pragma once

#include "../extensions/files/LockedPath.h"
#include "../extensions/trust/Sha256.h"
#include <array>

class GameExecutable final {
public:
    static bool EpicLayout() noexcept {
        const auto* image = reinterpret_cast<const BYTE*>(GetModuleHandleW(nullptr));
        if (reinterpret_cast<uintptr_t>(image) != 0x400000) {
            return false;
        }
        const auto* header = reinterpret_cast<const IMAGE_DOS_HEADER*>(image);
        const auto* pe = reinterpret_cast<const IMAGE_NT_HEADERS32*>(image + header->e_lfanew);
        return pe->FileHeader.Machine == IMAGE_FILE_MACHINE_I386
            && pe->FileHeader.TimeDateStamp == 0x68A5B87C
            && pe->OptionalHeader.SizeOfImage == 0x1E78000
            && pe->OptionalHeader.AddressOfEntryPoint == 0x1414920;
    }

    static bool Epic() noexcept {
        static const bool verified = EpicLayout() && __MatchesDigest();
        return verified;
    }

private:
    GameExecutable() = delete;

    static bool __MatchesDigest() noexcept {
        try {
            std::array<wchar_t, 32768> path{};
            const auto length = GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
            if (!length || length >= path.size()) {
                return false;
            }
            const LockedPath executable(path.data(), false);
            return Sha256::Hex(Sha256::Digest(executable.Read(32 * 1024 * 1024)))
                == "FE70E785B8961A4F579F49111D3F319863ACE0170395471C984591B50482ECDE";
        } catch (...) {
            return false;
        }
    }
};
