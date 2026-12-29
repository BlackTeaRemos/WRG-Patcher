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
        return __ResolvePath(_handle, false);
    }
    std::wstring LoaderPath() const {
        return __ResolvePath(_handle, true);
    }
    void RequireInside(const LockedPath& directory) const {
        directory.RequireContains(_handle, "Extension path escapes its enabled mod");
    }
    void RequireContains(HANDLE candidate, const char* failure) const {
        std::wstring parent = FinalPath();
        if (parent.back() != L'\\') {
            parent.push_back(L'\\');
        }
        const std::wstring path = __ResolvePath(candidate, false);
        if (path.size() <= parent.size() || _wcsnicmp(path.c_str(), parent.c_str(), parent.size()) != 0) {
            throw std::runtime_error(failure);
        }
        if (parent[5] == L':') {
            // Confirm the drive still resolves identically.
            const LockedPath resolvedParent(path.substr(0, parent.size() - 1), true);
            if (!SameFile(resolvedParent)) {
                throw std::runtime_error(failure);
            }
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
    static std::wstring __ResolvePath(HANDLE handle, bool forLoader) {
        // Wine mounts may lack volume GUIDs.
        static const HMODULE NATIVE_LIBRARY = GetModuleHandleW(L"ntdll.dll");
        static const bool IS_WINE = NATIVE_LIBRARY && GetProcAddress(NATIVE_LIBRARY, "wine_get_version") != nullptr;
        const bool drivePath = forLoader || IS_WINE;
        const DWORD flags = FILE_NAME_NORMALIZED | (drivePath ? VOLUME_NAME_DOS : VOLUME_NAME_GUID);
        std::wstring path(MAX_PATH + 64, L'\0');
        DWORD written = GetFinalPathNameByHandleW(handle, path.data(), static_cast<DWORD>(path.size()), flags);
        if (written > 32768) {
            throw std::runtime_error("Extension path exceeds the supported length");
        }
        if (written >= path.size()) {
            path.resize(written);
            written = GetFinalPathNameByHandleW(handle, path.data(), static_cast<DWORD>(path.size()), flags);
        }
        if (!written) {
            const DWORD error = GetLastError();
            const char* form = drivePath ? "DOS" : "GUID";
            throw std::runtime_error(std::string("Cannot resolve an extension path (") + form
                + ", Win32 error " + std::to_string(error) + ")");
        }
        if (written >= path.size()) {
            throw std::runtime_error("Extension path changed while resolving it");
        }
        path.resize(written);
        if (!drivePath) {
            if (!path.starts_with(L"\\\\?\\Volume{") || path.find(L"}\\") == std::wstring::npos) {
                throw std::runtime_error("Verified extensions require a stable local volume path");
            }
            return path;
        }
        if (path.size() <= 7 || !path.starts_with(L"\\\\?\\")
            || path[5] != L':' || path[6] != L'\\'
            || !((path[4] >= L'A' && path[4] <= L'Z')
                || (path[4] >= L'a' && path[4] <= L'z'))) {
            throw std::runtime_error("Verified extension loading requires an absolute local drive path");
        }
        if (IS_WINE) {
            const auto drive = path.substr(4, 3);
            const UINT type = GetDriveTypeW(drive.c_str());
            if (type != DRIVE_FIXED && type != DRIVE_REMOVABLE && type != DRIVE_RAMDISK && type != DRIVE_CDROM) {
                throw std::runtime_error("Verified extensions require a local Wine drive");
            }
        }
        return path;
    }

    HANDLE _handle = INVALID_HANDLE_VALUE;
    BY_HANDLE_FILE_INFORMATION _information{};
};
