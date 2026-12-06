#pragma once

#include "../ByteReader.h"

namespace wrg::ndf::composition {

class DeflateBits final {
public:
    explicit DeflateBits(std::span<const std::uint8_t> bytes) : _reader(bytes) {}

    unsigned Read(unsigned width) {
        while (_available < width) {
            _pending |= static_cast<unsigned>(_reader.Byte()) << _available;
            _available += 8;
        }
        const unsigned value = _pending & ((1u << width) - 1);
        _pending >>= width;
        _available -= width;
        return value;
    }

    std::span<const std::uint8_t> Stored() {
        _pending = 0;
        _available = 0;
        const unsigned length = Read(16);
        if ((length ^ Read(16)) != 0xffff) {
            throw std::runtime_error("Invalid NDF stored DEFLATE block");
        }
        return _reader.Read(length);
    }

    std::size_t Remaining() const { return _reader.Remaining(); }

private:
    ByteReader _reader;
    unsigned _pending = 0;
    unsigned _available = 0;
};

}
