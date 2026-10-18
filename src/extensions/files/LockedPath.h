#pragma once
#include <windows.h>
#include <cstdint>
#include <span>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

class LockedPath {
public:
    LockedPath(const std::wstring& path, bool directory) {
        _handle = CreateFileW(path.c_str(), GENERIC_READ,
            directory ? FILE_SHARE_READ | FILE_SHARE_WRITE : FILE_SHARE_READ,
            nullptr, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT
                | (directory ? FILE_FLAG_BACKUP_SEMANTICS : FILE_FLAG_SEQUENTIAL_SCAN), nullptr);
        if (_handle == INVALID_HANDLE_VALUE) {
            throw std::runtime_error("Cannot lock an extension path for verification");
        }
        BY_HANDLE_FILE_INFORMATION information{};
        if (!GetFileInformationByHandle(_handle, &information)
            || (information.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)
            || ((information.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) != directory) {
            CloseHandle(_handle);
            _handle = INVALID_HANDLE_VALUE;
            throw std::runtime_error("Extension paths must be regular files and directories, not reparse points");
        }
        _information = information;
    }
    ~LockedPath() {
        if (_handle != INVALID_HANDLE_VALUE) {
            CloseHandle(_handle);
        }
    }
    LockedPath(const LockedPath&) = delete;
    LockedPath& operator=(const LockedPath&) = delete;
    LockedPath(LockedPath&& other) noexcept
        : _handle(std::exchange(other._handle, INVALID_HANDLE_VALUE)), _information(other._information) {
    }

    std::wstring FinalPath() const {
        return __ResolvePath(VOLUME_NAME_GUID);
    }
    std::wstring LoaderPath() const {
        std::wstring path = __ResolvePath(VOLUME_NAME_DOS);
        if (path.size() <= 7 || !path.starts_with(L"\\\\?\\")
            || path[5] != L':' || path[6] != L'\\'
            || !((path[4] >= L'A' && path[4] <= L'Z')
                || (path[4] >= L'a' && path[4] <= L'z'))) {
            throw std::runtime_error("Verified extension loading requires an absolute local drive path");
        }
        return path;
    }
    void RequireInside(const LockedPath& directory) const {
        std::wstring parent = directory.FinalPath();
        if (parent.empty() || parent.back() != L'\\') {
            parent.push_back(L'\\');
        }
        const std::wstring path = FinalPath();
        if (path.size() <= parent.size() || _wcsnicmp(path.c_str(), parent.c_str(), parent.size()) != 0) {
            throw std::runtime_error("Extension path escapes its enabled mod");
        }
    }
    std::vector<std::uint8_t> Read(std::size_t maximum) const {
        LARGE_INTEGER size{};
        LARGE_INTEGER start{};
        if (!GetFileSizeEx(_handle, &size) || size.QuadPart <= 0
            || static_cast<std::uint64_t>(size.QuadPart) > maximum
            || !SetFilePointerEx(_handle, start, nullptr, FILE_BEGIN)) {
            throw std::runtime_error("Extension file has an invalid size");
        }
        std::vector<std::uint8_t> bytes(static_cast<std::size_t>(size.QuadPart));
        std::size_t position = 0;
        while (position < bytes.size()) {
            const DWORD requested = static_cast<DWORD>(bytes.size() - position);
            DWORD received = 0;
            if (!ReadFile(_handle, bytes.data() + position, requested, &received, nullptr) || !received) {
                throw std::runtime_error("Cannot read the locked extension file");
            }
            position += received;
        }
        return bytes;
    }
    bool SameFile(const LockedPath& other) const {
        return _information.dwVolumeSerialNumber == other._information.dwVolumeSerialNumber
            && _information.nFileIndexHigh == other._information.nFileIndexHigh
            && _information.nFileIndexLow == other._information.nFileIndexLow;
    }
    static bool Exists(const std::wstring& path) {
        if (GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES) {
            return true;
        }
        const DWORD error = GetLastError();
        if (error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND) {
            return false;
        }
        throw std::runtime_error("Cannot determine whether an extension file exists");
    }

private:
    std::wstring __ResolvePath(DWORD volumeName) const {
        const DWORD flags = FILE_NAME_NORMALIZED | volumeName;
        const DWORD length = GetFinalPathNameByHandleW(_handle, nullptr, 0, flags);
        if (!length || length > 32768) {
            throw std::runtime_error("Cannot resolve an extension path");
        }
        std::wstring path(length, L'\0');
        const DWORD written = GetFinalPathNameByHandleW(_handle, path.data(), length, flags);
        if (!written || written >= length) {
            throw std::runtime_error("Extension path changed while resolving it");
        }
        path.resize(written);
        return path;
    }

    HANDLE _handle = INVALID_HANDLE_VALUE;
    BY_HANDLE_FILE_INFORMATION _information{};
};
