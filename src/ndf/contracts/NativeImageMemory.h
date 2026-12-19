#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <windows.h>

namespace wrg::ndf {

class NativeImageMemory final {
public:
    template<std::size_t Length>
    static bool MatchesCode(HMODULE module, uintptr_t address,
                            const std::array<uint8_t, Length>& expected) noexcept {
        std::array<uint8_t, Length> actual{};
        return Read(module, address, actual, true) && actual == expected;
    }

    template<typename Element, std::size_t Length>
    static bool Read(HMODULE module, uintptr_t address, std::array<Element, Length>& result, bool code) noexcept {
        MEMORY_BASIC_INFORMATION region{};
        const auto* location = reinterpret_cast<const void*>(address);
        constexpr auto bytes = sizeof(Element) * Length;
        if (!VirtualQuery(location, &region, sizeof(region)) || region.AllocationBase != module
            || region.State != MEM_COMMIT || region.Type != MEM_IMAGE
            || (region.Protect & (PAGE_GUARD | PAGE_NOACCESS))
            || bytes > region.RegionSize - (address - reinterpret_cast<uintptr_t>(region.BaseAddress))) {
            return false;
        }
        constexpr DWORD executable = PAGE_EXECUTE | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY;
        if (code && !(region.Protect & executable)) {
            return false;
        }
        SIZE_T received = 0;
        return ReadProcessMemory(GetCurrentProcess(), location, result.data(), bytes, &received)
            && received == bytes;
    }
private:
    NativeImageMemory() = delete;
};

}
