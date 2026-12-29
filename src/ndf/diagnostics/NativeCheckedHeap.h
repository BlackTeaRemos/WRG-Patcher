#pragma once

#include "../../internal.h"
#include "../../wp_util.h"
#include "../contracts/NativeBuildContract.h"
#include <array>
#include <atomic>
#include <cstring>
#include <string_view>

namespace wrg::ndf {

class NativeCheckedHeap final {
public:
    static constexpr bool Required(const NativeBuildContract& build, std::wstring_view mode = {}) noexcept {
        return build.HasSharedLayout() && mode != L"stock";
    }

    static bool Install(const NativeBuildContract& build) noexcept {
        if (_installed) { return true; }
        wchar_t mode[16]{};
        const DWORD length = GetEnvironmentVariableW(L"WRG_NDF_NATIVE_HEAP", mode, _countof(mode));
        const std::wstring_view selected = length < _countof(mode)
            ? std::wstring_view(mode, length) : std::wstring_view{};
        if (!Required(build, selected)) { return true; }

        const uintptr_t CONTEXT = build.IsEpic() ? 0x0052B41Fu : 0x0052AD0Fu;
        const uintptr_t CALL = CONTEXT + 16;
        const uintptr_t IMPORT = build.IsEpic() ? 0x0192128Cu : 0x0191310Cu;
        constexpr std::array<uint8_t, 27> steamExpected{
            0x6A, 0x00, 0x6A, 0x00, 0x6A, 0x00,
            0xC6, 0x45, 0xFC, 0x02,
            0xC7, 0x07, 0xFC, 0x2B, 0x93, 0x01,
            0xFF, 0x15, 0x0C, 0x31, 0x91, 0x01,
            0x89, 0x47, 0x04, 0x85, 0xC0
        };
        constexpr std::array<uint8_t, 27> epicExpected{
            0x6A, 0x00, 0x6A, 0x00, 0x6A, 0x00,
            0xC6, 0x45, 0xFC, 0x02,
            0xC7, 0x07, 0xBC, 0x0C, 0x94, 0x01,
            0xFF, 0x15, 0x8C, 0x12, 0x92, 0x01,
            0x89, 0x47, 0x04, 0x85, 0xC0
        };
        const auto& expected = build.IsEpic() ? epicExpected : steamExpected;
        std::array<uint8_t, steamExpected.size()> actual{};
        SIZE_T received = 0;
        if (!ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<const void*>(CONTEXT),
                actual.data(), actual.size(), &received)
            || received != actual.size() || actual != expected) {
            return false;
        }
        const auto kernel = GetModuleHandleW(L"kernel32.dll");
        const auto ntdll = GetModuleHandleW(L"ntdll.dll");
        if (!kernel || !ntdll) { return false; }
        const auto original = GetProcAddress(kernel, "HeapCreate");
        uintptr_t imported = 0;
        if (!original || !ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<const void*>(IMPORT),
                &imported, sizeof(imported), &received)
            || received != sizeof(imported) || imported != reinterpret_cast<uintptr_t>(original)) {
            return false;
        }
        const auto create = reinterpret_cast<NativeCreate>(GetProcAddress(ntdll, "RtlCreateHeap"));
        if (!create) { return false; }
        wp::VProtectGuard guard(reinterpret_cast<void*>(CALL), 6, PAGE_EXECUTE_READWRITE);
        if (!guard || std::memcmp(reinterpret_cast<const void*>(CONTEXT), expected.data(), expected.size()) != 0) {
            return false;
        }
        static_assert(sizeof(uintptr_t) == sizeof(uint32_t));
        _create = create;
        _original = reinterpret_cast<Win32Create>(original);
        std::array<uint8_t, 6> patch{0xE8, 0, 0, 0, 0, 0x90};
        const uint32_t displacement = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(&Create) - (CALL + 5));
        std::memcpy(patch.data() + 1, &displacement, sizeof(displacement));
        std::memcpy(reinterpret_cast<void*>(CALL), patch.data(), patch.size());
        if (!FlushInstructionCache(GetCurrentProcess(), reinterpret_cast<void*>(CALL), patch.size())) {
            std::memcpy(reinterpret_cast<void*>(CALL), expected.data() + (CALL - CONTEXT), patch.size());
            FlushInstructionCache(GetCurrentProcess(), reinterpret_cast<void*>(CALL), patch.size());
            return false;
        }
        _installed = true;
        try { wrg_log(L"NDF-CHECKED-NATIVE-HEAP", g_modsroot, L"revision 131545; engine-private heaps only"); }
        catch (...) { }
        return true;
    }

private:
    using NativeCreate = PVOID (NTAPI*)(ULONG, PVOID, SIZE_T, SIZE_T, PVOID, PVOID);
    using Win32Create = HANDLE (WINAPI*)(DWORD, SIZE_T, SIZE_T);

    static HANDLE WINAPI Create(DWORD options, SIZE_T initial, SIZE_T maximum) noexcept {
        if (options || initial || maximum) {
            return _original(options, initial, maximum);
        }
        constexpr ULONG checked = 0x02u | 0x20u | 0x40u;
        HANDLE heap = _create(checked, nullptr, 0, 0, nullptr, nullptr);
        ULONG mode = 0;
        SIZE_T returned = 0;
        if (!heap || !HeapQueryInformation(heap, HeapCompatibilityInformation,
                &mode, sizeof(mode), &returned) || mode != 0 || returned != sizeof(mode)) {
            if (heap) { HeapDestroy(heap); }
            SetLastError(ERROR_NOT_SUPPORTED);
            return nullptr;
        }
        if (!_reported.exchange(true, std::memory_order_relaxed)) {
            try { wrg_log(L"NDF-CHECKED-NATIVE-HEAP-CREATED", g_modsroot, L"standard serialized heap"); }
            catch (...) { }
        }
        return heap;
    }

    inline static bool _installed = false;
    inline static NativeCreate _create = nullptr;
    inline static Win32Create _original = nullptr;
    inline static std::atomic<bool> _reported{false};
};

}
