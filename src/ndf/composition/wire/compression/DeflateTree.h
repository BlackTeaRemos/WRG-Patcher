#pragma once

#include "DeflateBits.h"
#include <array>

namespace wrg::ndf::composition {

class DeflateTree final {
public:
    explicit DeflateTree(std::span<const std::uint8_t> lengths) {
        for (auto length : lengths) {
            if (length > 15) {
                throw std::runtime_error("Invalid DEFLATE code length");
            }
            if (length) {
                ++_counts[length];
            }
        }
        unsigned next = 0;
        for (unsigned length = 1; length <= 15; ++length) {
            next = (next + _counts[length - 1]) << 1;
            if (next + _counts[length] > (1u << length)) {
                throw std::runtime_error("Oversubscribed NDF DEFLATE tree");
            }
            _firstCode[length] = next;
            _firstSymbol[length] = _symbols.size();
            for (unsigned symbol = 0; symbol < lengths.size(); ++symbol) {
                if (lengths[symbol] == length) {
                    _symbols.push_back(symbol);
                }
            }
        }
    }

    unsigned Read(DeflateBits& input) const {
        unsigned code = 0;
        for (unsigned length = 1; length <= 15; ++length) {
            code = (code << 1) | input.Read(1);
            if (code >= _firstCode[length] && code - _firstCode[length] < _counts[length]) {
                return _symbols[_firstSymbol[length] + code - _firstCode[length]];
            }
        }
        throw std::runtime_error("Invalid NDF DEFLATE symbol");
    }

private:
    std::array<unsigned, 16> _counts{};
    std::array<unsigned, 16> _firstCode{};
    std::array<std::size_t, 16> _firstSymbol{};
    std::vector<unsigned> _symbols;
};

}
