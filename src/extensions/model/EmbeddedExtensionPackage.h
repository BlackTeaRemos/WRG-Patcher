#pragma once
#include "../ExtensionContract.h"
#include <algorithm>
#include <cstdint>
#include <span>
#include <stdexcept>

/** Bounded views into a locked DLL's signed overlay; no image code is executed. */
class EmbeddedExtensionPackage {
public:
    explicit EmbeddedExtensionPackage(std::span<const std::uint8_t> bytes) {
        if (bytes.size() < ExtensionContract::FOOTER_BYTES
            || bytes.size() > ExtensionContract::MAX_PACKAGE_BYTES) {
            throw std::runtime_error("Extension embedded package size is invalid");
        }
        const auto footer = bytes.last(ExtensionContract::FOOTER_BYTES);
        if (!std::equal(footer.begin(), footer.begin() + 16, ExtensionContract::PACKAGE_MAGIC)) {
            throw std::runtime_error("Extension has no supported embedded signature");
        }
        const auto imageSize = __ReadUnsigned(footer.subspan(16, 8));
        const auto manifestSize = __ReadUnsigned(footer.subspan(24, 4));
        if (__ReadUnsigned(footer.subspan(28, 4)) != 0 || imageSize == 0
            || imageSize > ExtensionContract::MAX_IMAGE_BYTES || manifestSize == 0
            || manifestSize > ExtensionContract::MAX_MANIFEST_BYTES
            || imageSize + manifestSize + ExtensionContract::SIGNATURE_BYTES
                + ExtensionContract::FOOTER_BYTES != bytes.size()) {
            throw std::runtime_error("Extension embedded signature boundaries are invalid");
        }
        const auto imageLength = static_cast<std::size_t>(imageSize);
        const auto manifestLength = static_cast<std::size_t>(manifestSize);
        _image = bytes.first(imageLength);
        _manifest = bytes.subspan(imageLength, manifestLength);
        _signature = bytes.subspan(imageLength + manifestLength, ExtensionContract::SIGNATURE_BYTES);
    }

    std::span<const std::uint8_t> Image() const {
        return _image;
    }

    std::span<const std::uint8_t> Manifest() const {
        return _manifest;
    }

    std::span<const std::uint8_t> Signature() const {
        return _signature;
    }

private:
    std::span<const std::uint8_t> _image;
    std::span<const std::uint8_t> _manifest;
    std::span<const std::uint8_t> _signature;

    static std::uint64_t __ReadUnsigned(std::span<const std::uint8_t> bytes) {
        std::uint64_t value = 0;
        for (std::size_t bytePosition = 0; bytePosition < bytes.size(); ++bytePosition) {
            value |= static_cast<std::uint64_t>(bytes[bytePosition]) << (bytePosition * 8);
        }
        return value;
    }
};
