#pragma once
#include "../ExtensionContract.h"
#include "../trust/ExtensionTrustKey.h"
#include <charconv>
#include <cstdint>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <array>

class SignedManifest {
public:
    SignedManifest() = default;
    std::string version;
    std::string gameHash;
    std::string imageHash;
    std::uint64_t imageSize = 0;

    static SignedManifest Parse(std::span<const std::uint8_t> bytes) {
        std::string_view text(reinterpret_cast<const char*>(bytes.data()), bytes.size());
        std::array<std::string_view, 11> lines{};
        for (auto& line : lines) {
            const auto end = text.find('\n');
            if (end == std::string_view::npos) {
                throw std::runtime_error("Extension manifest must have eleven LF-terminated lines");
            }
            line = text.substr(0, end);
            text.remove_prefix(end + 1);
        }
        if (!text.empty() || lines[0] != "WRG-EXTENSION-MANIFEST/1"
            || lines[1] != "id=blacktearemos.extensions" || lines[2] != "file=blacktearemos_extensions.dll"
            || lines[4] != "arch=x86" || lines[5] != "host_api=1.0" || lines[6] != "contract=2"
            || __Field(lines[10], "key_id=") != ExtensionTrustKey::KEY_ID) {
            throw std::runtime_error("Extension manifest identity or compatibility contract is unsupported");
        }
        SignedManifest manifest;
        manifest.version = __Field(lines[3], "version=");
        __Version(manifest.version);
        manifest.gameHash = __Field(lines[7], "game_sha256=");
        manifest.imageHash = __Field(lines[8], "dll_sha256=");
        __Hash(manifest.gameHash);
        __Hash(manifest.imageHash);
        const auto size = __Field(lines[9], "dll_size=");
        const auto parsed = std::from_chars(size.data(), size.data() + size.size(), manifest.imageSize);
        if (parsed.ec != std::errc{} || parsed.ptr != size.data() + size.size()
            || manifest.imageSize == 0 || manifest.imageSize > ExtensionContract::MAX_IMAGE_BYTES) {
            throw std::runtime_error("Extension manifest image size is invalid");
        }
        return manifest;
    }

private:
    static std::string_view __Field(std::string_view line, std::string_view prefix) {
        if (!line.starts_with(prefix)) {
            throw std::runtime_error("Extension manifest field order is invalid");
        }
        return line.substr(prefix.size());
    }
    static void __Hash(std::string_view text) {
        if (text.size() != 64 || text.find_first_not_of("0123456789ABCDEF") != std::string_view::npos) {
            throw std::runtime_error("Extension manifest must use uppercase SHA-256 values");
        }
    }
    static void __Version(std::string_view text) {
        for (unsigned component = 0; component < 3; ++component) {
            const auto end = text.find('.');
            const auto word = text.substr(0, end);
            unsigned value = 0;
            const auto parsed = std::from_chars(word.data(), word.data() + word.size(), value);
            if (word.empty() || parsed.ec != std::errc{} || parsed.ptr != word.data() + word.size()
                || value > 65535 || (component < 2) != (end != std::string_view::npos)) {
                throw std::runtime_error("Extension version must have three numeric components");
            }
            if (end == std::string_view::npos) {
                break;
            }
            text.remove_prefix(end + 1);
        }
    }
};
