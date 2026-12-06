#pragma once

#include "../../internal.h"
#include "../memory/PreparationHeap.h"
#include <cstdint>
#include <cwchar>
#include <limits>

namespace wrg::ndf {

class PreparationMemory final {
public:
    static void ReleaseCaches() noexcept {
        const auto before = Capture();
        HEAP_OPTIMIZE_RESOURCES_INFORMATION options{HEAP_OPTIMIZE_RESOURCES_CURRENT_VERSION, 0};
        const bool optimized =
            HeapSetInformation(GetProcessHeap(), HeapOptimizeResources, &options, sizeof(options)) != FALSE;
        const DWORD error = optimized ? ERROR_SUCCESS : GetLastError();
        const auto after = Capture();
        const auto heaps = memory::PreparationHeap::Statistics();
        wchar_t detail[448]{};
        swprintf_s(detail,
                   L"optimized=%u error=%lu free-before=%llu free-after=%llu "
                   L"largest-before=%llu largest-after=%llu reserved-before=%llu reserved-after=%llu "
                   L"heaps-created=%llu heaps-destroyed=%llu",
                   optimized ? 1u : 0u, error, before.freeBytes, after.freeBytes, before.largestFreeBytes,
                   after.largestFreeBytes, before.reservedBytes, after.reservedBytes,
                   static_cast<unsigned long long>(heaps.created), static_cast<unsigned long long>(heaps.destroyed));
        try {
            wrg_log(L"NDF-PREPARATION-MEMORY", g_modsroot, detail);
        } catch (...) {
        }
    }

private:
    struct Snapshot {
        unsigned long long freeBytes = 0;
        unsigned long long largestFreeBytes = 0;
        unsigned long long reservedBytes = 0;
    };

    static Snapshot Capture() noexcept {
        Snapshot result;
        std::uintptr_t address = 0;
        MEMORY_BASIC_INFORMATION region{};
        while (VirtualQuery(reinterpret_cast<const void *>(address), &region, sizeof(region)) == sizeof(region)) {
            const auto bytes = static_cast<unsigned long long>(region.RegionSize);
            if (region.State == MEM_FREE) {
                result.freeBytes += bytes;
                if (bytes > result.largestFreeBytes) {
                    result.largestFreeBytes = bytes;
                }
            } else if (region.State == MEM_RESERVE) {
                result.reservedBytes += bytes;
            }
            const auto base = reinterpret_cast<std::uintptr_t>(region.BaseAddress);
            if (!region.RegionSize || region.RegionSize > (std::numeric_limits<std::uintptr_t>::max)() - base) {
                break;
            }
            const auto next = base + region.RegionSize;
            if (next <= address) {
                break;
            }
            address = next;
        }
        return result;
    }
};

}
