#pragma once

#include "../../ndf/composition/wire/ByteReader.h"
#include "../../extensions/trust/Sha256.h"
#include <array>
#include <optional>

namespace wrg::mods {

class ResourceDelta final {
public:
    using Bytes = std::vector<std::uint8_t>;
    using Digest = std::array<std::uint8_t, 32>;

    static Bytes Apply(std::span<const std::uint8_t> wire, std::optional<std::span<const std::uint8_t>> baseline,
                       const Digest &stage) {
        ndf::composition::ByteReader reader(wire);
        if (reader.Text(8) != std::string_view("WGRDRSD\0", 8) || reader.Word() != 1) {
            throw std::runtime_error("Unsupported resource delta contract");
        }
        if (ReadDigest(reader) != stage) {
            throw std::runtime_error("Resource delta requires a different declared parent stage");
        }
        const bool hasBaseline = reader.Boolean();
        std::optional<Digest> expectedBaseline;
        if (hasBaseline) {
            expectedBaseline = ReadDigest(reader);
        }
        const auto baselineLength = reader.LargeWord();
        if (hasBaseline != baseline.has_value() || (!hasBaseline && baselineLength != 0) ||
            (baseline && (baselineLength != baseline->size() || Sha256::Digest(*baseline) != *expectedBaseline))) {
            throw std::runtime_error("Resource delta does not match its exact parent content");
        }
        const auto expectedResult = ReadDigest(reader);
        const auto resultLength = reader.LargeWord();
        if (baselineLength > UINT32_MAX || resultLength > UINT32_MAX) {
            throw std::runtime_error("Resource delta exceeds native member capacity");
        }
        const auto count = reader.Word();
        if (count > reader.Remaining() / 9) {
            throw std::runtime_error("Resource operation count exceeds payload");
        }
        auto preflight = reader;
        std::uint64_t extent = 0;
        for (std::size_t index = 0; index < count; ++index) {
            const auto kind = preflight.Byte();
            if (kind > 1) {
                throw std::runtime_error("Unknown resource delta operation");
            }
            const auto offset = kind == 0 ? preflight.LargeWord() : 0;
            const auto length = preflight.LargeWord();
            if (!length || length > resultLength - extent) {
                throw std::runtime_error("Resource delta operation exceeds its result extent");
            }
            if (kind == 0) {
                if (!baseline || offset > baseline->size() || length > baseline->size() - offset) {
                    throw std::runtime_error("Resource delta copy is outside its parent content");
                }
            } else {
                preflight.Read(static_cast<std::size_t>(length));
            }
            extent += length;
        }
        preflight.Finish();
        if (extent != resultLength) {
            throw std::runtime_error("Resource delta output extent is incomplete");
        }
        Bytes result;
        result.reserve(static_cast<std::size_t>(resultLength));
        for (std::size_t index = 0; index < count; ++index) {
            const auto kind = reader.Byte();
            const auto offset = kind == 0 ? reader.LargeWord() : 0;
            const auto length = reader.LargeWord();
            if (!length || length > resultLength - result.size()) {
                throw std::runtime_error("Resource delta operation exceeds its result extent");
            }
            if (kind == 0) {
                if (!baseline || offset > baseline->size() || length > baseline->size() - offset) {
                    throw std::runtime_error("Resource delta copy is outside its parent content");
                }
                const auto source =
                    baseline->subspan(static_cast<std::size_t>(offset), static_cast<std::size_t>(length));
                result.insert(result.end(), source.begin(), source.end());
            } else if (kind == 1) {
                const auto source = reader.Read(static_cast<std::size_t>(length));
                result.insert(result.end(), source.begin(), source.end());
            } else {
                throw std::runtime_error("Unknown resource delta operation");
            }
        }
        reader.Finish();
        if (result.size() != resultLength || Sha256::Digest(result) != expectedResult) {
            throw std::runtime_error("Resource delta result differs from its declared content");
        }
        return result;
    }

private:
    static Digest ReadDigest(ndf::composition::ByteReader &reader) {
        Digest result;
        const auto bytes = reader.Read(result.size());
        std::copy(bytes.begin(), bytes.end(), result.begin());
        return result;
    }
};

}
