#pragma once

#include "../../wp_util.h"
#include <stdexcept>
#include <string>

namespace wrg::mods {

class MetadataFile {
public:
    static std::string Read(const std::wstring& path) {
        wp::HandleGuard file(CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ,
            nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
        LARGE_INTEGER size{};
        if (!file || !GetFileSizeEx(file.get(), &size) || size.QuadPart <= 0
            || size.QuadPart > 1024 * 1024) {
            throw std::runtime_error("Cannot read mod startup metadata");
        }
        std::string text(static_cast<std::size_t>(size.QuadPart), '\0');
        DWORD read = 0;
        if (!ReadFile(file.get(), text.data(), static_cast<DWORD>(text.size()), &read, nullptr)
            || read != text.size()) {
            throw std::runtime_error("Mod startup metadata is incomplete");
        }
        return text;
    }

    static std::wstring Wide(const std::string& text) {
        if (text.empty() || text.find('\0') != std::string::npos || text.size() > 32767) {
            throw std::runtime_error("Invalid mod startup path");
        }
        int length = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS,
            text.data(), static_cast<int>(text.size()), nullptr, 0);
        if (!length) {
            throw std::runtime_error("Invalid UTF-8 mod startup path");
        }
        std::wstring result(length, L'\0');
        MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(),
            static_cast<int>(text.size()), result.data(), length);
        return result;
    }

    static std::string Utf8(const wchar_t* text) {
        int length = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, text, -1,
            nullptr, 0, nullptr, nullptr);
        if (!length) {
            throw std::runtime_error("Invalid enabled mod name");
        }
        std::string result(length, '\0');
        WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, text, -1,
            result.data(), length, nullptr, nullptr);
        result.pop_back();
        return result;
    }

    static std::wstring Path(std::wstring path) {
        if (path.starts_with(L"\\\\?\\UNC\\")) {
            path = L"\\\\" + path.substr(8);
        } else if (path.starts_with(L"\\\\?\\")) {
            path.erase(0, 4);
        }
        if (path.size() >= MAX_PATH || path.find_first_of(L"\"\r\n") != std::wstring::npos) {
            throw std::runtime_error("Mod startup path exceeds the supported path limit");
        }
        wchar_t full[MAX_PATH]{};
        DWORD length = GetFullPathNameW(path.c_str(), MAX_PATH, full, nullptr);
        if (!length || length >= MAX_PATH) {
            throw std::runtime_error("Cannot resolve mod startup path");
        }
        return full;
    }

private:
    MetadataFile() = delete;
};

}
