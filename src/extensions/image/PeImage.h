#pragma once
#include <windows.h>
#include <cstdint>
#include <cstring>
#include <span>
#include <stdexcept>
#include <string>
#include <vector>

class PeImage {
public:
    explicit PeImage(std::span<const std::uint8_t> bytes) : _bytes(bytes) {
        const auto dos = At<IMAGE_DOS_HEADER>(0);
        if (dos.e_magic != IMAGE_DOS_SIGNATURE || dos.e_lfanew < static_cast<LONG>(sizeof(IMAGE_DOS_HEADER))) {
            throw std::runtime_error("Extension is not a PE image");
        }
        const std::size_t signatureOffset = static_cast<std::size_t>(dos.e_lfanew);
        if (At<DWORD>(signatureOffset) != IMAGE_NT_SIGNATURE) {
            throw std::runtime_error("Extension PE signature is invalid");
        }
        const std::size_t fileOffset = signatureOffset + sizeof(DWORD);
        const auto file = At<IMAGE_FILE_HEADER>(fileOffset);
        if (file.Machine != IMAGE_FILE_MACHINE_I386 || !(file.Characteristics & IMAGE_FILE_DLL)
            || !file.NumberOfSections || file.NumberOfSections > 96
            || file.SizeOfOptionalHeader != sizeof(IMAGE_OPTIONAL_HEADER32)) {
            throw std::runtime_error("Extension must be a bounded x86 DLL image");
        }
        const std::size_t optionalOffset = fileOffset + sizeof(IMAGE_FILE_HEADER);
        _optional = At<IMAGE_OPTIONAL_HEADER32>(optionalOffset);
        if (_optional.Magic != IMAGE_NT_OPTIONAL_HDR32_MAGIC
            || _optional.NumberOfRvaAndSizes != IMAGE_NUMBEROF_DIRECTORY_ENTRIES
            || !_optional.SizeOfImage || _optional.SizeOfHeaders > bytes.size()) {
            throw std::runtime_error("Extension optional header is invalid");
        }
        const std::size_t sectionOffset = optionalOffset + sizeof(IMAGE_OPTIONAL_HEADER32);
        for (unsigned sectionIndex = 0; sectionIndex < file.NumberOfSections; ++sectionIndex) {
            auto section = At<IMAGE_SECTION_HEADER>(sectionOffset + sectionIndex * sizeof(IMAGE_SECTION_HEADER));
            if (static_cast<std::uint64_t>(section.PointerToRawData) + section.SizeOfRawData > bytes.size()) {
                throw std::runtime_error("Extension section exceeds its file");
            }
            _sections.push_back(section);
        }
    }
    template<typename Value> Value At(std::size_t offset) const {
        if (offset > _bytes.size() || sizeof(Value) > _bytes.size() - offset) {
            throw std::runtime_error("Extension PE field is outside the file");
        }
        Value value{};
        std::memcpy(&value, _bytes.data() + offset, sizeof(value));
        return value;
    }
    std::size_t Offset(DWORD address, std::size_t length) const {
        for (const auto& section : _sections) {
            if (address < section.VirtualAddress) {
                continue;
            }
            const std::uint64_t delta = static_cast<std::uint64_t>(address) - section.VirtualAddress;
            if (delta <= section.SizeOfRawData && length <= section.SizeOfRawData - delta) {
                return static_cast<std::size_t>(section.PointerToRawData + delta);
            }
        }
        throw std::runtime_error("Extension PE address has no file-backed section");
    }
    template<typename Value> Value Rva(DWORD address) const {
        return At<Value>(Offset(address, sizeof(Value)));
    }
    std::string Name(DWORD address) const {
        std::string result;
        for (unsigned characterIndex = 0; characterIndex < 260; ++characterIndex) {
            if (address > MAXDWORD - characterIndex) {
                break;
            }
            const auto character = Rva<unsigned char>(address + characterIndex);
            if (!character) {
                return result;
            }
            if (character < 32 || character > 126) {
                break;
            }
            result.push_back(static_cast<char>(character));
        }
        throw std::runtime_error("Extension PE name is malformed");
    }
    IMAGE_DATA_DIRECTORY Directory(unsigned index) const {
        if (index >= IMAGE_NUMBEROF_DIRECTORY_ENTRIES) {
            throw std::runtime_error("Extension PE directory index is invalid");
        }
        return _optional.DataDirectory[index];
    }
    bool Executable(DWORD address) const {
        for (const auto& section : _sections) {
            if ((section.Characteristics & IMAGE_SCN_MEM_EXECUTE) && address >= section.VirtualAddress
                && static_cast<std::uint64_t>(address) - section.VirtualAddress < section.SizeOfRawData) {
                return true;
            }
        }
        return false;
    }

private:
    std::span<const std::uint8_t> _bytes;
    IMAGE_OPTIONAL_HEADER32 _optional{};
    std::vector<IMAGE_SECTION_HEADER> _sections;
};
