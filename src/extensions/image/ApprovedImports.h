#pragma once
#include "PeImage.h"
#include <array>
#include <string_view>

class ApprovedImports {
public:
    static void Require(const PeImage& image) {
        __Ordinary(image);
        __Delayed(image);
    }

private:
    ApprovedImports() = delete;
    static void __Name(std::string name) {
        for (char& character : name) {
            if (character >= 'A' && character <= 'Z') {
                character += 'a' - 'A';
            }
        }
        static constexpr std::array<std::string_view, 13> ALLOWED{{
            "kernel32.dll", "ntdll.dll", "user32.dll", "gdi32.dll", "advapi32.dll", "bcrypt.dll",
            "crypt32.dll", "ole32.dll", "oleaut32.dll", "shell32.dll", "shlwapi.dll", "d3d11.dll", "dxgi.dll"
        }};
        if (name.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789-.") != std::string::npos) {
            throw std::runtime_error("Extension dependency must be a system DLL basename");
        }
        for (auto allowed : ALLOWED) {
            if (name == allowed) {
                return;
            }
        }
        if ((name.starts_with("api-ms-win-") || name.starts_with("ext-ms-win-")) && name.ends_with(".dll")) {
            return;
        }
        throw std::runtime_error("Extension has an unapproved dependency: " + name);
    }
    static void __Ordinary(const PeImage& image) {
        const auto directory = image.Directory(IMAGE_DIRECTORY_ENTRY_IMPORT);
        if (!directory.VirtualAddress && !directory.Size) {
            return;
        }
        const auto start = image.Offset(directory.VirtualAddress, directory.Size);
        for (std::size_t offset = 0; offset + sizeof(IMAGE_IMPORT_DESCRIPTOR) <= directory.Size;
            offset += sizeof(IMAGE_IMPORT_DESCRIPTOR)) {
            const auto descriptor = image.At<IMAGE_IMPORT_DESCRIPTOR>(start + offset);
            if (!descriptor.Name && !descriptor.FirstThunk && !descriptor.OriginalFirstThunk
                && !descriptor.TimeDateStamp && !descriptor.ForwarderChain) {
                return;
            }
            __Name(image.Name(descriptor.Name));
        }
        throw std::runtime_error("Extension import table is unterminated");
    }
    static void __Delayed(const PeImage& image) {
        const auto directory = image.Directory(IMAGE_DIRECTORY_ENTRY_DELAY_IMPORT);
        if (!directory.VirtualAddress && !directory.Size) {
            return;
        }
        const auto start = image.Offset(directory.VirtualAddress, directory.Size);
        using Descriptor = std::array<DWORD, 8>;
        for (std::size_t offset = 0; offset + sizeof(Descriptor) <= directory.Size; offset += sizeof(Descriptor)) {
            const auto descriptor = image.At<Descriptor>(start + offset);
            if (descriptor == Descriptor{}) {
                return;
            }
            if (descriptor[0] != 1) {
                throw std::runtime_error("Extension delayed imports must use relative addresses");
            }
            __Name(image.Name(descriptor[1]));
        }
        throw std::runtime_error("Extension delayed import table is unterminated");
    }
};
