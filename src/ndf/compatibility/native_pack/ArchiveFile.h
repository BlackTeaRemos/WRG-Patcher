#pragma once

#include "../../composition/wire/ByteReader.h"
#include "../../../extensions/trust/Sha256.h"
#include "../../../extensions/files/LockedPath.h"
#include <algorithm>
#include <mutex>
#include <optional>
#include "../../../wp_util.h"

namespace wrg::ndf {

class ArchiveFile final {
public:
    explicit ArchiveFile(const std::wstring &path)
        : _path(path), _file(CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                                         FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_OVERLAPPED, nullptr)) {
        BY_HANDLE_FILE_INFORMATION info{};
        LARGE_INTEGER length{};
        if (!_file || !GetFileInformationByHandle(_file.get(), &info) ||
            (info.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) ||
            !GetFileSizeEx(_file.get(), &length) || length.QuadPart < 0 || length.QuadPart > UINT32_MAX) {
            throw std::runtime_error("Cannot open native NDF archive or input");
        }
        _length = static_cast<std::uint32_t>(length.QuadPart);
    }

    const std::wstring &Path() const noexcept { return _path; }
    std::uint32_t Length() const { return _length; }

    void RequireInside(const LockedPath &directory) const {
        const auto parent = directory.FinalPath() + L"\\";
        wchar_t path[MAX_PATH + 64]{};
        const DWORD length =
            GetFinalPathNameByHandleW(_file.get(), path, MAX_PATH + 64, FILE_NAME_NORMALIZED | VOLUME_NAME_GUID);
        if (!length || length >= MAX_PATH + 64 || length <= parent.size() ||
            _wcsnicmp(path, parent.c_str(), parent.size()) != 0) {
            throw std::runtime_error("Native archive escapes its declared directory");
        }
    }

    void ReadInto(std::uint32_t offset, std::span<std::uint8_t> output) const {
        if (offset > _length || output.size() > _length - offset) {
            throw std::runtime_error("Native archive extent is outside the file");
        }
        if (output.empty()) {
            return;
        }
        wp::HandleGuard event(CreateEventW(nullptr, TRUE, FALSE, nullptr));
        if (!event) {
            throw std::runtime_error("Cannot create native archive read event");
        }
        std::size_t position = 0;
        while (position < output.size()) {
            OVERLAPPED operation{};
            operation.hEvent = event.get();
            operation.Offset = offset + static_cast<DWORD>(position);
            const auto requested = static_cast<DWORD>((std::min)(output.size() - position, std::size_t{1024 * 1024}));
            DWORD received = 0;
            const auto immediate = ReadFile(_file.get(), output.data() + position, requested, &received, &operation);
            if (!immediate && GetLastError() != ERROR_IO_PENDING) {
                throw std::runtime_error("Cannot read native archive extent");
            }
            if (!GetOverlappedResult(_file.get(), &operation, &received, TRUE) || !received || received > requested) {
                throw std::runtime_error("Cannot complete native archive extent read");
            }
            position += received;
        }
    }

    std::vector<std::uint8_t> Read(std::uint32_t offset, std::uint32_t length) const {
        if (offset > _length || length > _length - offset) {
            throw std::runtime_error("Native archive extent is outside the file");
        }
        std::vector<std::uint8_t> bytes(length);
        ReadInto(offset, bytes);
        return bytes;
    }

    std::array<std::uint8_t, 32> Digest() const {
        const std::lock_guard lock(_digestRead);
        if (_digest) {
            return *_digest;
        }
        _digest = RangeDigest(0, _length);
        return *_digest;
    }

    std::array<std::uint8_t, 32> RangeDigest(std::uint32_t offset, std::uint32_t size) const {
        if (offset > _length || size > _length - offset) {
            throw std::runtime_error("Invalid archive digest range");
        }
        Sha256 digest;
        std::vector<std::uint8_t> buffer((std::min)(size, 1024u * 1024u));
        while (size > 0) {
            const auto length = (std::min)(size, static_cast<std::uint32_t>(buffer.size()));
            const auto bytes = std::span(buffer).first(length);
            ReadInto(offset, bytes);
            digest.Update(bytes);
            offset += length;
            size -= length;
        }
        return digest.Finish();
    }

private:
    std::wstring _path;
    wp::HandleGuard _file;
    mutable std::mutex _digestRead;
    mutable std::optional<std::array<std::uint8_t, 32>> _digest;
    std::uint32_t _length = 0;
};

}
