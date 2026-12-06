#pragma once

#include "NationResolver.h"
#include "../../bootstrap/StartupFailure.h"
#include <cwchar>

class NationVoiceStorage {
public:
    static void __fastcall Resize(void* cells, void*, unsigned int stockCells) {
        static_assert(sizeof(void*) == 4);
        static_assert(NationCatalog::STOCK_COUNT * CELLS_PER_COUNTRY == 0x5CB8);
        if (!cells || stockCells != NationCatalog::STOCK_COUNT * CELLS_PER_COUNTRY) {
            StartupFailure::Stop("Unexpected native nation voice table layout");
        }
        DescriptorList list{};
        std::memcpy(&list, static_cast<const BYTE*>(cells) - sizeof(list), sizeof(list));
        if (list.count && (!list.data || list.count >
            (UINTPTR_MAX - reinterpret_cast<std::uintptr_t>(list.data)) / sizeof(*list.data))) {
            StartupFailure::Stop("Invalid native nation voice descriptor list");
        }

        unsigned int rows = NationCatalog::STOCK_COUNT;
        unsigned int customDescriptors = 0;
        for (unsigned int index = 0; index < list.count; ++index) {
            const BYTE* descriptor = list.data[index];
            if (!descriptor) {
                StartupFailure::Stop("Null native nation voice descriptor");
            }
            DescriptorIndices indices{};
            std::memcpy(&indices, descriptor + 0x28, sizeof(indices));
            const int country = NationResolver::Resolve(indices.countryToken);
            if (country < 0 || static_cast<unsigned int>(country) >= NationCatalog::MAX_COUNT
                || indices.type >= NationNativeLayout::VOICE_TYPES
                || indices.action >= NationNativeLayout::VOICE_ACTIONS) {
                StartupFailure::Stop("Native nation voice descriptor indices exceed the supported layout");
            }
            const auto countryIndex = static_cast<unsigned int>(country);
            if (countryIndex >= NationCatalog::STOCK_COUNT) {
                ++customDescriptors;
                if (countryIndex >= rows) {
                    rows = countryIndex + 1;
                }
            }
        }

        const unsigned int requiredCells = rows * CELLS_PER_COUNTRY;
        wchar_t message[160]{};
        std::swprintf(message, 160, L"%u rows, %u cells, %u descriptors (%u custom)",
            rows, requiredCells, list.count, customDescriptors);
        wrg_log(L"NATIONS-VOICE-LAYOUT", g_modsroot, message);
        reinterpret_cast<NativeResize>(NationNativeLayout::Address(NationNativeLayout::VOICE_RESIZE))(
            cells, requiredCells);
    }

private:
    static constexpr unsigned int CELLS_PER_COUNTRY =
        NationNativeLayout::VOICE_TYPES * NationNativeLayout::VOICE_ACTIONS;

    struct DescriptorList {
        const BYTE* const* data;
        std::uint32_t count;
    };

    struct DescriptorIndices {
        std::uint16_t countryToken;
        std::uint16_t reserved;
        std::uint32_t type;
        std::uint32_t action;
    };

    static_assert(sizeof(DescriptorList) == 8);
    static_assert(sizeof(DescriptorIndices) == 12);
    using NativeResize = void (__thiscall*)(void*, unsigned int);
};
