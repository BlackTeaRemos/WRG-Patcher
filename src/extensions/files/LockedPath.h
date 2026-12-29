#pragma once
#include "../../wp_util.h"
#include <windows.h>
#include <cstdint>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

class LockedPath {
public:
    LockedPath(const std::wstring& path, bool directory)
        : _handle(CreateFileW(path.c_str(), GENERIC_READ,
            directory ? FILE_SHARE_READ | FILE_SHARE_WRITE : FILE_SHARE_READ,
            nullptr, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT
                | (directory ? FILE_FLAG_BACKUP_SEMANTICS : FILE_FLAG_SEQUENTIAL_SCAN), nullptr)) {
        if (!_handle) {
            __Fail(path, "Cannot open path for verification", GetLastError());
        }
        if (!GetFileInformationByHandle(_handle.get(), &_information)) {
            __Fail(path, "Cannot query path information", GetLastError());
        }
        const DWORD attributes = _information.dwFileAttributes;
        if (((attributes & FILE_ATTRIBUTE_DIRECTORY) != 0) != directory) {
            __Fail(path, directory ? "Expected directory" : "Expected regular file", ERROR_SUCCESS, attributes);
        }
        if (attributes & FILE_ATTRIBUTE_REPARSE_POINT) {
            if (!directory || !__IsWine()) {
                __Fail(path, "Reparse point refused", ERROR_SUCCESS, attributes);
            }
            __VerifyWineMount(path);
        }
    }

    LockedPath(const LockedPath&) = delete;
    LockedPath& operator=(const LockedPath&) = delete;
    LockedPath(LockedPath&&) noexcept = default;

    std::wstring FinalPath() const {
        return __ResolvePath(_handle.get(), false);
    }
    std::wstring LoaderPath() const {
        return __ResolvePath(_handle.get(), true);
    }
    void RequireInside(const LockedPath& directory) const {
        directory.RequireContains(_handle.get(), "Extension path escapes its enabled mod");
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
        if (!GetFileSizeEx(_handle.get(), &size) || size.QuadPart <= 0
            || static_cast<std::uint64_t>(size.QuadPart) > maximum
            || !SetFilePointerEx(_handle.get(), start, nullptr, FILE_BEGIN)) {
            throw std::runtime_error("Extension file has an invalid size");
        }
        std::vector<std::uint8_t> bytes(static_cast<std::size_t>(size.QuadPart));
        std::size_t position = 0;
        while (position < bytes.size()) {
            const DWORD requested = static_cast<DWORD>(bytes.size() - position);
            DWORD received = 0;
            if (!ReadFile(_handle.get(), bytes.data() + position, requested, &received, nullptr) || !received) {
                throw std::runtime_error("Cannot read the locked extension file");
            }
            position += received;
        }
        return bytes;
    }
    bool SameFile(const LockedPath& other) const {
        return __SameIdentity(other._information);
    }
    static bool Exists(const std::wstring& path) {
        if (GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES) {
            return true;
        }
        const DWORD error = GetLastError();
        if (error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND) {
            return false;
        }
        __Fail(path, "Cannot determine whether an extension file exists", error);
    }

private:
    [[noreturn]] static void __Fail(const std::wstring& path, std::string_view reason, DWORD error,
        DWORD attributes = INVALID_FILE_ATTRIBUTES) {
        std::string message(reason);
        if (error != ERROR_SUCCESS) {
            message += " (Win32 error " + std::to_string(error) + ")";
        }
        if (attributes != INVALID_FILE_ATTRIBUTES) {
            message += " (attributes " + std::to_string(attributes) + ")";
        }
        const std::wstring display = path.size() > 768
            ? path.substr(0, 256) + L"..." + path.substr(path.size() - 509) : path;
        char utf8[3072]{};
        const int length = WideCharToMultiByte(CP_UTF8, 0, display.c_str(), -1,
            utf8, static_cast<int>(sizeof(utf8)), nullptr, nullptr);
        if (length > 1) {
            message += " | ";
            message += utf8;
        }
        throw std::runtime_error(message);
    }

    static bool __IsWine() noexcept {
        static const HMODULE library = GetModuleHandleW(L"ntdll.dll");
        static const bool wine = library && GetProcAddress(library, "wine_get_version") != nullptr;
        return wine;
    }

    void __VerifyWineMount(const std::wstring& path) {
        const DWORD attributes = _information.dwFileAttributes;
        FILE_ATTRIBUTE_TAG_INFO tag{};
        if (!GetFileInformationByHandleEx(_handle.get(), FileAttributeTagInfo, &tag, sizeof(tag))) {
            __Fail(path, "Cannot identify Wine directory link", GetLastError(), attributes);
        }
        if (tag.ReparseTag != IO_REPARSE_TAG_MOUNT_POINT) {
            __Fail(path, "Wine directory reparse tag refused " + std::to_string(tag.ReparseTag),
                ERROR_SUCCESS, attributes);
        }

        wp::HandleGuard target(CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
            nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr));
        if (!target) {
            __Fail(path, "Cannot open Wine mount target", GetLastError(), attributes);
        }
        BY_HANDLE_FILE_INFORMATION resolved{};
        if (!GetFileInformationByHandle(target.get(), &resolved)) {
            __Fail(path, "Cannot query Wine mount target", GetLastError(), attributes);
        }
        if (!(resolved.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)
            || (resolved.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)
            || (!resolved.nFileIndexHigh && !resolved.nFileIndexLow)
            || !__SameIdentity(resolved)) {
            __Fail(path, "Wine mount target identity mismatch", ERROR_SUCCESS, resolved.dwFileAttributes);
        }
        bool samePath = false;
        try {
            samePath = __ResolvePath(_handle.get(), true) == __ResolvePath(target.get(), true);
        } catch (const std::runtime_error& error) {
            __Fail(path, error.what(), ERROR_SUCCESS, attributes);
        }
        if (!samePath) {
            __Fail(path, "Wine mount changed during verification", ERROR_SUCCESS, attributes);
        }
        _handle = std::move(target);
        _information = resolved;
    }

    bool __SameIdentity(const BY_HANDLE_FILE_INFORMATION& other) const noexcept {
        return _information.dwVolumeSerialNumber == other.dwVolumeSerialNumber
            && _information.nFileIndexHigh == other.nFileIndexHigh
            && _information.nFileIndexLow == other.nFileIndexLow;
    }

    static std::wstring __ResolvePath(HANDLE handle, bool forLoader) {
        const bool drivePath = forLoader || __IsWine();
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
        if (__IsWine()) {
            const auto drive = path.substr(4, 3);
            const UINT type = GetDriveTypeW(drive.c_str());
            if (type != DRIVE_FIXED && type != DRIVE_REMOVABLE && type != DRIVE_RAMDISK && type != DRIVE_CDROM) {
                throw std::runtime_error("Verified extensions require a local Wine drive");
            }
        }
        return path;
    }

    wp::HandleGuard _handle;
    BY_HANDLE_FILE_INFORMATION _information{};
};
