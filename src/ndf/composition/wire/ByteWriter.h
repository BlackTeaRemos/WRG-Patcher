#pragma once

#include "ByteReader.h"

namespace wrg::ndf::composition {

class ByteWriter final {
public:
    explicit ByteWriter(std::size_t capacity = 0) { _bytes.reserve(capacity); }

    static std::uint32_t Size(std::uint64_t length) {
        if (length > UINT32_MAX) {
            throw std::runtime_error("NDF data exceeds the native size limit");
        }
        return static_cast<std::uint32_t>(length);
    }

    static void SetWord(std::span<std::uint8_t> bytes, std::size_t offset, std::uint32_t value) {
        if (offset > bytes.size() || bytes.size() - offset < 4) {
            throw std::runtime_error("NDF word is outside the output");
        }
        for (unsigned index = 0; index < 4; ++index) {
            bytes[offset + index] = static_cast<std::uint8_t>(value >> (index * 8));
        }
    }

    std::size_t Position() const { return _bytes.size(); }

    void Byte(std::uint8_t value) { _bytes.push_back(value); }

    void Bytes(std::span<const std::uint8_t> bytes) { _bytes.insert(_bytes.end(), bytes.begin(), bytes.end()); }

    void RawText(std::string_view text) { _bytes.insert(_bytes.end(), text.begin(), text.end()); }

    void Text(std::string_view text) {
        Word(Size(text.size()));
        RawText(text);
    }

    void Word(std::uint32_t value) {
        auto offset = Position();
        _bytes.resize(offset + 4);
        Patch(offset, value);
    }

    void LargeWord(std::uint64_t value) {
        Word(static_cast<std::uint32_t>(value));
        Word(static_cast<std::uint32_t>(value >> 32));
    }

    void Patch(std::size_t offset, std::uint32_t value) { SetWord(_bytes, offset, value); }

    std::vector<std::uint8_t> Finish() && { return std::move(_bytes); }

private:
    std::vector<std::uint8_t> _bytes;
};

}
