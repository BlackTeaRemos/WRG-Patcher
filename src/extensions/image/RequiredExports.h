#pragma once
#include "PeImage.h"
#include "../ExtensionContract.h"
#include <array>
#include <string_view>

class RequiredExports {
public:
    static void Require(const PeImage& image) {
        const auto directory = image.Directory(IMAGE_DIRECTORY_ENTRY_EXPORT);
        if (directory.Size < sizeof(IMAGE_EXPORT_DIRECTORY)) {
            throw std::runtime_error("Extension has no export directory");
        }
        image.Offset(directory.VirtualAddress, directory.Size);
        const auto table = image.Rva<IMAGE_EXPORT_DIRECTORY>(directory.VirtualAddress);
        if (table.NumberOfFunctions > 65536 || table.NumberOfNames > 65536) {
            throw std::runtime_error("Extension export table is too large");
        }
        const auto functions = image.Offset(table.AddressOfFunctions, table.NumberOfFunctions * sizeof(DWORD));
        const auto names = image.Offset(table.AddressOfNames, table.NumberOfNames * sizeof(DWORD));
        const auto ordinals = image.Offset(table.AddressOfNameOrdinals, table.NumberOfNames * sizeof(WORD));
        std::array<bool, ExtensionContract::EXPORTS.size()> found{};
        for (DWORD nameIndex = 0; nameIndex < table.NumberOfNames; ++nameIndex) {
            const auto name = image.Name(image.At<DWORD>(names + nameIndex * sizeof(DWORD)));
            for (std::size_t requiredIndex = 0; requiredIndex < found.size(); ++requiredIndex) {
                if (name != ExtensionContract::EXPORTS[requiredIndex]) {
                    continue;
                }
                const auto ordinal = image.At<WORD>(ordinals + nameIndex * sizeof(WORD));
                if (ordinal >= table.NumberOfFunctions || found[requiredIndex]) {
                    throw std::runtime_error("Extension export is duplicated or invalid");
                }
                const auto address = image.At<DWORD>(functions + ordinal * sizeof(DWORD));
                if (!image.Executable(address) || (address >= directory.VirtualAddress
                    && static_cast<std::uint64_t>(address) < static_cast<std::uint64_t>(directory.VirtualAddress) + directory.Size)) {
                    throw std::runtime_error("Extension export is forwarded or not executable");
                }
                found[requiredIndex] = true;
            }
        }
        for (bool present : found) {
            if (!present) {
                throw std::runtime_error("Extension is missing a required ABI export");
            }
        }
    }

private:
    RequiredExports() = delete;
};
