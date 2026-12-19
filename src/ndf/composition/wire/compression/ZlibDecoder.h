#pragma once

#include "DeflateTree.h"
#include <algorithm>

namespace wrg::ndf::composition {

class ZlibDecoder final {
public:
    static void Decode(std::span<const std::uint8_t> bytes, std::vector<std::uint8_t>& output,
                       std::size_t length, bool syncFlush) {
        if (bytes.size() < 6 || (bytes[0] & 15) != 8 || (bytes[0] >> 4) > 7
            || (bytes[1] & 32) || ((bytes[0] << 8) | bytes[1]) % 31) {
            throw std::runtime_error("Invalid NDF zlib header");
        }
        const std::size_t start = output.size();
        const std::size_t limit = start + length;
        DeflateBits input(bytes.subspan(2));
        bool final = false;
        while (!final) {
            final = input.Read(1) != 0;
            const auto type = input.Read(2);
            if (type == 0) {
                auto stored = input.Stored();
                if (stored.size() > limit - output.size()) {
                    throw std::runtime_error("NDF stored block exceeds the decoded extent");
                }
                output.insert(output.end(), stored.begin(), stored.end());
                const bool marker = bytes[bytes.size() - 4] == 0 && bytes[bytes.size() - 3] == 0
                    && bytes[bytes.size() - 2] == 0xff && bytes.back() == 0xff;
                if (!final && syncFlush && marker && stored.empty() && !input.Remaining()) {
                    break;
                }
            } else if (type == 1 || type == 2) {
                auto [literals, distances] = type == 1 ? __Fixed() : __Dynamic(input);
                __Block(input, output, start, limit, literals, distances);
            } else {
                throw std::runtime_error("Reserved NDF DEFLATE block");
            }
        }
        if (output.size() != limit || (final && input.Remaining() != 4)) {
            throw std::runtime_error("NDF zlib stream has an invalid decoded extent");
        }
        if (final) {
            std::uint32_t low = 1, high = 0;
            for (const auto value : std::span<const std::uint8_t>(output).subspan(start)) {
                low = (low + value) % 65521;
                high = (high + low) % 65521;
            }
            unsigned expected = 0;
            for (auto value : bytes.last(4)) {
                expected = (expected << 8) | value;
            }
            if (expected != ((high << 16) | low)) {
                throw std::runtime_error("NDF zlib checksum is invalid");
            }
        }
    }

private:
    static std::pair<DeflateTree, DeflateTree> __Fixed() {
        std::array<std::uint8_t, 288> lengths{};
        std::fill_n(lengths.begin(), 144, 8);
        std::fill_n(lengths.begin() + 144, 112, 9);
        std::fill_n(lengths.begin() + 256, 24, 7);
        std::fill_n(lengths.begin() + 280, 8, 8);
        std::array<std::uint8_t, 32> distance{};
        distance.fill(5);
        return {DeflateTree(lengths), DeflateTree(distance)};
    }

    static std::pair<DeflateTree, DeflateTree> __Dynamic(DeflateBits& input) {
        const unsigned literals = input.Read(5) + 257;
        const unsigned distances = input.Read(5) + 1;
        const unsigned codes = input.Read(4) + 4;
        constexpr std::array<unsigned, 19> ORDER{16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15};
        std::array<std::uint8_t, 19> alphabet{};
        for (unsigned index = 0; index < codes; ++index) {
            alphabet[ORDER[index]] = static_cast<std::uint8_t>(input.Read(3));
        }
        const DeflateTree tree(alphabet);
        std::vector<std::uint8_t> lengths;
        while (lengths.size() < literals + distances) {
            const auto symbol = tree.Read(input);
            if (symbol < 16) {
                lengths.push_back(static_cast<std::uint8_t>(symbol));
                continue;
            }
            if (symbol == 16 && lengths.empty()) {
                throw std::runtime_error("Invalid NDF DEFLATE repeat");
            }
            const auto repeat = symbol == 16 ? input.Read(2) + 3
                : symbol == 17 ? input.Read(3) + 3 : input.Read(7) + 11;
            if (repeat > literals + distances - lengths.size()) {
                throw std::runtime_error("NDF DEFLATE code repeat exceeds its table");
            }
            lengths.insert(lengths.end(), repeat, symbol == 16 ? lengths.back() : 0);
        }
        if (!lengths[256]) {
            throw std::runtime_error("NDF DEFLATE tree has no end marker");
        }
        return {DeflateTree(std::span<const std::uint8_t>(lengths).first(literals)),
            DeflateTree(std::span<const std::uint8_t>(lengths).subspan(literals))};
    }

    static void __Block(DeflateBits& input, std::vector<std::uint8_t>& output, std::size_t start,
                        std::size_t limit, const DeflateTree& literals, const DeflateTree& distances) {
        constexpr std::array<unsigned, 29> LENGTHS{3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27,
            31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
        constexpr std::array<unsigned, 30> DISTANCES{1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97,
            129, 193, 257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577};
        for (;;) {
            auto symbol = literals.Read(input);
            if (symbol == 256) {
                return;
            }
            if (symbol < 256) {
                if (output.size() == limit) {
                    throw std::runtime_error("NDF DEFLATE literals exceed the declared extent");
                }
                output.push_back(static_cast<std::uint8_t>(symbol));
                continue;
            }
            const unsigned code = symbol - 257;
            if (code >= LENGTHS.size()) {
                throw std::runtime_error("Invalid NDF DEFLATE length");
            }
            const auto count = LENGTHS[code] + input.Read(code < 8 || code == 28 ? 0 : code / 4 - 1);
            const auto distanceCode = distances.Read(input);
            if (distanceCode >= DISTANCES.size()) {
                throw std::runtime_error("Invalid NDF DEFLATE distance code");
            }
            const auto distance = DISTANCES[distanceCode] + input.Read(distanceCode < 4 ? 0 : distanceCode / 2 - 1);
            if (distance > output.size() - start || count > limit - output.size()) {
                throw std::runtime_error("NDF DEFLATE back-reference exceeds the declared extent");
            }
            for (unsigned index = 0; index < count; ++index) {
                const auto byte = output[output.size() - distance];
                output.push_back(byte);
            }
        }
    }
};

}
