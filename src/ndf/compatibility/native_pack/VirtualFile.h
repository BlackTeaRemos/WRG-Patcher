#pragma once

#include "../../../extensions/trust/Sha256.h"
#include <algorithm>
#include <cstdint>
#include <memory>
#include <span>
#include <stdexcept>
#include <vector>

namespace wrg::ndf {

class VirtualFile {
public:
    using Bytes = std::vector<std::uint8_t>;
    virtual ~VirtualFile() = default;
    virtual std::uint32_t Length() const noexcept = 0;
    virtual void Read(std::uint32_t offset, std::span<std::uint8_t> output) const = 0;

    std::array<std::uint8_t, 32> Digest() const {
        Sha256 hash;
        Bytes buffer((std::min)(Length(), 1024u * 1024u));
        for (std::uint32_t offset = 0; offset < Length();) {
            const auto count = (std::min)(Length() - offset, static_cast<std::uint32_t>(buffer.size()));
            auto bytes = std::span(buffer).first(count);
            Read(offset, bytes);
            hash.Update(bytes);
            offset += count;
        }
        return hash.Finish();
    }
};

class MemoryVirtualFile final : public VirtualFile {
public:
    explicit MemoryVirtualFile(Bytes bytes) : _bytes(std::move(bytes)) {
        if (_bytes.size() > UINT32_MAX) {
            throw std::runtime_error("Virtual rule file exceeds the native extent");
        }
    }

    std::uint32_t Length() const noexcept override {
        return static_cast<std::uint32_t>(_bytes.size());
    }

    void Read(std::uint32_t offset, std::span<std::uint8_t> output) const override {
        if (offset > Length() || output.size() > Length() - offset) {
            throw std::runtime_error("Virtual file read is outside the admitted extent");
        }
        if (!output.empty()) {
            std::copy_n(_bytes.data() + offset, output.size(), output.data());
        }
    }

private:
    Bytes _bytes;
};

}
