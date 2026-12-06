#pragma once

#include "Receipt.h"
#include "../compatibility/native_pack/ArchiveFile.h"
#include "../composition/wire/ByteWriter.h"
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstring>
#include <string>

namespace wrg::ndf::cache {

class FileStore final {
public:
    using Bytes = std::vector<std::uint8_t>;
    using Digest = std::array<std::uint8_t, 32>;
    using Checksum = std::array<std::uint8_t, 16>;

    struct Payload {
        Bytes bytes;
        Digest digest;
        Checksum checksum;
    };

    explicit FileStore(const std::wstring& path)
        : _directory(OpenDirectory(path)), _path(_directory.LoaderPath()) {}

    Payload Read(const Digest& key, std::uint32_t kind, std::uint32_t maximum) const {
        const ArchiveFile file(Path(key, kind));
        file.RequireInside(_directory);
        const auto header = file.Read(0, 12);
        composition::ByteReader fields(header);
        if (fields.Text(4) != "NCCH" || fields.Word() != FORMAT_VERSION) {
            throw std::runtime_error("Unsupported NDF cache file");
        }
        const auto receiptSize = fields.Word();
        if (!receiptSize || receiptSize > Receipt::MAXIMUM_BYTES) {
            throw std::runtime_error("Invalid NDF cache receipt size");
        }
        const auto protectedReceipt = file.Read(12, receiptSize);
        const auto receipt = Receipt::Unprotect(protectedReceipt);
        composition::ByteReader proof(receipt);
        if (proof.Text(12) != "WRG-NDF-CACH" || proof.Word() != FORMAT_VERSION
            || proof.Word() != kind || !Equal(proof.Read(key.size()), key)) {
            throw std::runtime_error("NDF cache receipt does not match its inputs");
        }
        Payload payload;
        Copy(proof, payload.digest);
        Copy(proof, payload.checksum);
        const auto size = proof.Word();
        proof.Finish();
        if (!size || size > maximum
            || static_cast<std::uint64_t>(12) + receiptSize + size != file.Length()) {
            throw std::runtime_error("Invalid NDF cached payload extent");
        }
        payload.bytes = file.Read(12 + receiptSize, size);
        if (Sha256::Digest(payload.bytes) != payload.digest) {
            throw std::runtime_error("NDF cache payload authentication failed");
        }
        return payload;
    }

    Digest Write(const Digest& key, std::uint32_t kind, std::span<const std::uint8_t> bytes,
                 const Checksum& checksum) const {
        const auto digest = Sha256::Digest(bytes);
        composition::ByteWriter proof;
        proof.RawText("WRG-NDF-CACH");
        proof.Word(FORMAT_VERSION);
        proof.Word(kind);
        proof.Bytes(key);
        proof.Bytes(digest);
        proof.Bytes(checksum);
        proof.Word(composition::ByteWriter::Size(bytes.size()));
        const auto receipt = Receipt::Protect(std::move(proof).Finish());
        composition::ByteWriter header;
        header.RawText("NCCH");
        header.Word(FORMAT_VERSION);
        header.Word(composition::ByteWriter::Size(receipt.size()));
        header.Bytes(receipt);
        const auto prefix = std::move(header).Finish();

        std::array<std::uint8_t, 16> nonce{};
        if (BCryptGenRandom(nullptr, nonce.data(), static_cast<ULONG>(nonce.size()),
                BCRYPT_USE_SYSTEM_PREFERRED_RNG) < 0) {
            throw std::runtime_error("Cannot name NDF cache publication");
        }
        const auto name = Sha256::Hex(nonce);
        TemporaryFile temporary(_path + L"\\" + std::wstring(name.begin(), name.end()) + L".tmp");
        temporary.Write(prefix);
        temporary.Write(bytes);
        temporary.Publish(Path(key, kind));
        return digest;
    }

private:
    static constexpr std::uint32_t FORMAT_VERSION = 1;

    class TemporaryFile final {
    public:
        explicit TemporaryFile(const std::wstring& path)
            : _file(CreateFileW(path.c_str(), GENERIC_WRITE | DELETE, 0, nullptr,
                CREATE_NEW, FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_OPEN_REPARSE_POINT, nullptr)) {
            if (!_file) { throw std::runtime_error("Cannot create NDF cache publication"); }
        }

        ~TemporaryFile() {
            if (!_published) {
                FILE_DISPOSITION_INFO disposition{TRUE};
                SetFileInformationByHandle(_file.get(), FileDispositionInfo, &disposition, sizeof(disposition));
            }
        }

        void Write(std::span<const std::uint8_t> bytes) const {
            while (!bytes.empty()) {
                const auto count = static_cast<DWORD>((std::min)(bytes.size(), std::size_t{1024 * 1024}));
                DWORD written = 0;
                if (!WriteFile(_file.get(), bytes.data(), count, &written, nullptr) || !written || written > count) {
                    throw std::runtime_error("Cannot write NDF cache publication");
                }
                bytes = bytes.subspan(written);
            }
        }

        void Publish(const std::wstring& path) {
            if (!FlushFileBuffers(_file.get())) {
                throw std::runtime_error("Cannot flush NDF cache publication");
            }
            const auto nameBytes = path.size() * sizeof(wchar_t);
            const auto length = offsetof(FILE_RENAME_INFO, FileName) + nameBytes + sizeof(wchar_t);
            if (length > MAXDWORD) { throw std::runtime_error("NDF cache path exceeds the native limit"); }
            std::vector<std::uint8_t> storage(length);
            auto* rename = reinterpret_cast<FILE_RENAME_INFO*>(storage.data());
            rename->ReplaceIfExists = TRUE;
            rename->RootDirectory = nullptr;
            rename->FileNameLength = static_cast<DWORD>(nameBytes);
            std::memcpy(rename->FileName, path.data(), nameBytes);
            if (!SetFileInformationByHandle(_file.get(), FileRenameInfo, rename, static_cast<DWORD>(length))) {
                throw std::runtime_error("Cannot publish NDF cache file");
            }
            _published = true;
        }

    private:
        wp::HandleGuard _file;
        bool _published = false;
    };

    static LockedPath OpenDirectory(const std::wstring& path) {
        if (!CreateDirectoryW(path.c_str(), nullptr) && GetLastError() != ERROR_ALREADY_EXISTS) {
            throw std::runtime_error("Cannot create NDF cache directory");
        }
        return LockedPath(path, true);
    }

    std::wstring Path(const Digest& key, std::uint32_t kind) const {
        const auto name = Sha256::Hex(key);
        return _path + L"\\" + std::wstring(name.begin(), name.end()) + (kind == 0 ? L".ndfc" : L".ndfe");
    }

    template<std::size_t SIZE>
    static void Copy(composition::ByteReader& reader, std::array<std::uint8_t, SIZE>& output) {
        const auto bytes = reader.Read(SIZE);
        std::copy(bytes.begin(), bytes.end(), output.begin());
    }

    static bool Equal(std::span<const std::uint8_t> left, std::span<const std::uint8_t> right) {
        return left.size() == right.size() && std::equal(left.begin(), left.end(), right.begin());
    }

    LockedPath _directory;
    std::wstring _path;
};

}
