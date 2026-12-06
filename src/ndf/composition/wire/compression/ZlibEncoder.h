#pragma once

#include "../ByteWriter.h"
#include <algorithm>
#include <array>
#include <cstring>
#include <memory>

namespace wrg::ndf::composition {

class ZlibEncoder final {
public:
    static std::vector<std::uint8_t> Encode(std::span<const std::uint8_t> source) {
        ZlibEncoder encoder;
        encoder._bytes.reserve((std::min)(source.size() + 64, std::size_t{65536}));
        encoder._bytes = {0x78, 0x01};
        encoder.Bits(3, 3);
        encoder.Payload(source);
        encoder.Symbol(256);
        if (encoder._available) {
            encoder._bytes.push_back(static_cast<std::uint8_t>(encoder._pending));
        }
        std::uint32_t low = 1, high = 0;
        while (!source.empty()) {
            const auto count = (std::min)(source.size(), std::size_t{5552});
            for (const auto value : source.first(count)) {
                low += value;
                high += low;
            }
            low %= 65521;
            high %= 65521;
            source = source.subspan(count);
        }
        for (unsigned shift : {24u, 16u, 8u, 0u}) {
            encoder._bytes.push_back(static_cast<std::uint8_t>(((high << 16) | low) >> shift));
        }
        return std::move(encoder._bytes);
    }

private:
    struct Code {
        unsigned bits;
        unsigned width;
    };

    static constexpr std::array<unsigned, 29> LENGTHS{3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27,
        31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
    static constexpr std::array<unsigned, 30> DISTANCES{1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97,
        129, 193, 257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577};

    static constexpr auto SYMBOLS = [] {
        std::array<Code, 288> result{};
        for (unsigned value = 0; value < result.size(); ++value) {
            unsigned code = value < 144 ? value + 0x30 : value < 256 ? value - 144 + 0x190
                : value < 280 ? value - 256 : value - 280 + 0xc0;
            const unsigned width = value < 144 ? 8 : value < 256 ? 9 : value < 280 ? 7 : 8;
            unsigned reversed = 0;
            for (unsigned index = 0; index < width; ++index) {
                reversed = (reversed << 1) | (code & 1);
                code >>= 1;
            }
            result[value] = {reversed, width};
        }
        return result;
    }();

    static constexpr auto DISTANCE_BITS = [] {
        std::array<unsigned, 30> result{};
        for (unsigned value = 0; value < result.size(); ++value) {
            auto code = value;
            for (unsigned index = 0; index < 5; ++index) {
                result[value] = (result[value] << 1) | (code & 1);
                code >>= 1;
            }
        }
        return result;
    }();

    static constexpr auto LENGTH_CODES = [] {
        std::array<std::uint8_t, 259> result{};
        unsigned code = 0;
        for (unsigned length = 3; length < result.size(); ++length) {
            while (code + 1 < LENGTHS.size() && length >= LENGTHS[code + 1]) { ++code; }
            result[length] = static_cast<std::uint8_t>(code);
        }
        return result;
    }();

    static constexpr auto DISTANCE_CODES = [] {
        std::array<std::uint8_t, 512> result{};
        for (unsigned index = 0; index < result.size(); ++index) {
            const unsigned distance = index < 256 ? index + 1 : ((index - 256) << 7) + 1;
            unsigned code = 0;
            while (code + 1 < DISTANCES.size() && distance >= DISTANCES[code + 1]) { ++code; }
            result[index] = static_cast<std::uint8_t>(code);
        }
        return result;
    }();

    void Bits(unsigned value, unsigned width) {
        _pending |= value << _available;
        _available += width;
        while (_available >= 8) {
            _bytes.push_back(static_cast<std::uint8_t>(_pending));
            _pending >>= 8;
            _available -= 8;
        }
    }

    void Symbol(unsigned value) {
        const auto code = SYMBOLS[value];
        Bits(code.bits, code.width);
    }

    void Match(unsigned length, unsigned distance) {
        const auto lengthCode = LENGTH_CODES[length];
        const auto offset = distance - 1;
        const auto distanceCode = DISTANCE_CODES[offset < 256 ? offset : 256 + (offset >> 7)];
        Symbol(lengthCode + 257);
        Bits(length - LENGTHS[lengthCode], lengthCode < 8 || lengthCode == 28 ? 0 : lengthCode / 4 - 1);
        Bits(DISTANCE_BITS[distanceCode], 5);
        Bits(distance - DISTANCES[distanceCode], distanceCode < 4 ? 0 : distanceCode / 2 - 1);
    }

    static unsigned Bucket(std::span<const std::uint8_t> bytes, std::size_t offset) {
        const unsigned word = (static_cast<unsigned>(bytes[offset]) << 16)
            | (static_cast<unsigned>(bytes[offset + 1]) << 8) | bytes[offset + 2];
        return ((word * 0x9e3779b1u) >> 16) & 0xffff;
    }

    void Payload(std::span<const std::uint8_t> bytes) {
        auto latest = std::make_unique<std::array<std::uint32_t, 65536>>();
        latest->fill(UINT32_MAX);
        std::size_t position = 0;
        while (bytes.size() - position >= 3) {
            auto& candidate = (*latest)[Bucket(bytes, position)];
            const std::uint32_t previous = candidate;
            candidate = ByteWriter::Size(position);
            std::size_t length = 0;
            if (previous != UINT32_MAX && position - previous <= 32768) {
                const auto maximum = (std::min)(std::size_t{258}, bytes.size() - position);
                while (maximum - length >= sizeof(std::uint64_t)) {
                    std::uint64_t left, right;
                    std::memcpy(&left, bytes.data() + previous + length, sizeof(left));
                    std::memcpy(&right, bytes.data() + position + length, sizeof(right));
                    if (left != right) { break; }
                    length += sizeof(left);
                }
                while (length < maximum && bytes[previous + length] == bytes[position + length]) {
                    ++length;
                }
            }
            if (length < 3) {
                Symbol(bytes[position++]);
                continue;
            }
            Match(static_cast<unsigned>(length), static_cast<unsigned>(position - previous));
            const auto end = position + length;
            for (++position; position < end && bytes.size() - position >= 3; ++position) {
                (*latest)[Bucket(bytes, position)] = ByteWriter::Size(position);
            }
            position = end;
        }
        while (position < bytes.size()) {
            Symbol(bytes[position++]);
        }
    }

    std::vector<std::uint8_t> _bytes;
    unsigned _pending = 0;
    unsigned _available = 0;
};

}
