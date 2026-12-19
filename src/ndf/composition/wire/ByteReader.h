#pragma once

#include <cstdint>
#include <limits>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <windows.h>

namespace wrg::ndf::composition {

class ByteReader final {
public:
    explicit ByteReader(std::span<const std::uint8_t> bytes) noexcept : _bytes(bytes) {}

    std::size_t Position() const noexcept { return _position; }
    std::size_t Remaining() const noexcept { return _bytes.size() - _position; }

    std::span<const std::uint8_t> Read(std::size_t length) {
        if (length > Remaining()) {
            throw std::runtime_error("Truncated NDF data");
        }
        auto result = _bytes.subspan(_position, length);
        _position += length;
        return result;
    }

    std::uint8_t Byte() { return Read(1).front(); }

    std::uint32_t Word() {
        auto word = Read(4);
        return static_cast<std::uint32_t>(word[0])
            | (static_cast<std::uint32_t>(word[1]) << 8)
            | (static_cast<std::uint32_t>(word[2]) << 16)
            | (static_cast<std::uint32_t>(word[3]) << 24);
    }

    std::uint64_t LargeWord() {
        const std::uint64_t low = Word();
        return low | (static_cast<std::uint64_t>(Word()) << 32);
    }

    bool Boolean() {
        auto value = Byte();
        if (value > 1) {
            throw std::runtime_error("Invalid NDF boolean marker");
        }
        return value != 0;
    }

    std::size_t Count(std::size_t minimumSize) {
        auto count = static_cast<std::size_t>(Word());
        if (!minimumSize || count > MAXIMUM_ITEMS || count > Remaining() / minimumSize) {
            throw std::runtime_error("NDF record count exceeds the payload");
        }
        return count;
    }

    std::vector<std::uint8_t> Blob() {
        auto bytes = Read(Word());
        return {bytes.begin(), bytes.end()};
    }

    std::string Text() { return Text(Word()); }

    std::string Text(std::size_t length) {
        auto bytes = Read(length);
        if (bytes.empty()) {
            return {};
        }
        auto text = reinterpret_cast<const char*>(bytes.data());
        if (length > static_cast<std::size_t>((std::numeric_limits<int>::max)())
            || !MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS,
                text, static_cast<int>(length), nullptr, 0)) {
            throw std::runtime_error("NDF text is not valid UTF-8");
        }
        return {text, length};
    }

    void Finish() const {
        if (Remaining()) {
            throw std::runtime_error("Unexpected bytes after the NDF record");
        }
    }

private:
    static constexpr std::size_t MAXIMUM_ITEMS = 16 * 1024 * 1024;
    std::span<const std::uint8_t> _bytes;
    std::size_t _position = 0;
};

}
