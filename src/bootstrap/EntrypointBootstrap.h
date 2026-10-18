#pragma once
#include <windows.h>
#include <cstdint>
#include <cstring>
#include <cwchar>

extern "C" void WrgEntrypointThunk();
extern "C" std::uintptr_t WrgBootstrapEntryPoint;

class EntrypointBootstrap {
public:
    static bool Install() {
        static_assert(sizeof(void*) == 4, "The patcher bootstrap requires x86");
        wchar_t executable[MAX_PATH]{};
        const DWORD nameLength = GetModuleFileNameW(nullptr, executable, MAX_PATH);
        const wchar_t* separator = std::wcsrchr(executable, L'\\');
        if (!nameLength || nameLength >= MAX_PATH || !separator || _wcsicmp(separator + 1, L"WarGame3.exe") != 0) {
            return false;
        }
        auto* base = reinterpret_cast<unsigned char*>(GetModuleHandleW(nullptr));
        const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
        if (!base || dos->e_magic != IMAGE_DOS_SIGNATURE || dos->e_lfanew < static_cast<LONG>(sizeof(IMAGE_DOS_HEADER))
            || dos->e_lfanew > 1024 * 1024) {
            return false;
        }
        const auto* header = reinterpret_cast<const IMAGE_NT_HEADERS32*>(base + dos->e_lfanew);
        if (header->Signature != IMAGE_NT_SIGNATURE || header->FileHeader.Machine != IMAGE_FILE_MACHINE_I386
            || header->OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR32_MAGIC
            || header->OptionalHeader.SizeOfImage < sizeof(_original)
            || !header->OptionalHeader.AddressOfEntryPoint
            || header->OptionalHeader.AddressOfEntryPoint > header->OptionalHeader.SizeOfImage - sizeof(_original)) {
            return false;
        }
        auto* entry = base + header->OptionalHeader.AddressOfEntryPoint;
        MEMORY_BASIC_INFORMATION memory{};
        if (!VirtualQuery(entry, &memory, sizeof(memory)) || memory.State != MEM_COMMIT
            || (memory.Protect & PAGE_GUARD) || memory.RegionSize < sizeof(_original)
            || !(memory.Protect & (PAGE_EXECUTE | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY))
            || reinterpret_cast<std::uintptr_t>(entry) - reinterpret_cast<std::uintptr_t>(memory.BaseAddress)
                > memory.RegionSize - sizeof(_original)) {
            return false;
        }
        WrgBootstrapEntryPoint = reinterpret_cast<std::uintptr_t>(entry);
        std::memcpy(_original, entry, sizeof(_original));
        _redirect[0] = 0xE9;
        const std::uint32_t relative = static_cast<std::uint32_t>(
            reinterpret_cast<std::uintptr_t>(&WrgEntrypointThunk) - WrgBootstrapEntryPoint - sizeof(_redirect));
        std::memcpy(_redirect + 1, &relative, sizeof(relative));
        return __Write(entry, _redirect);
    }
    static bool Restore() {
        auto* entry = reinterpret_cast<void*>(WrgBootstrapEntryPoint);
        return entry && std::memcmp(entry, _redirect, sizeof(_redirect)) == 0 && __Write(entry, _original);
    }

private:
    EntrypointBootstrap() = delete;
    inline static unsigned char _original[5]{};
    inline static unsigned char _redirect[5]{};
    static bool __Write(void* destination, const unsigned char* bytes) {
        DWORD protection = 0;
        if (!VirtualProtect(destination, sizeof(_original), PAGE_EXECUTE_READWRITE, &protection)) {
            return false;
        }
        std::memcpy(destination, bytes, sizeof(_original));
        const BOOL flushed = FlushInstructionCache(GetCurrentProcess(), destination, sizeof(_original));
        DWORD ignored = 0;
        return VirtualProtect(destination, sizeof(_original), protection, &ignored) && flushed;
    }
};
