#pragma once

#include "ByteWriter.h"
#include "NativeValueLayout.h"
#include "../model/PortableValue.h"
#include <algorithm>
#include <optional>

namespace wrg::ndf::composition {

class NullImportCanonicalizer final {
public:
    static std::optional<PortableValue> Canonicalize(const PortableValue &value) {
        const auto ends = NullImportEnds(value);
        if (ends.empty()) {
            return std::nullopt;
        }

        const auto bytes = std::span<const std::uint8_t>(value.bytes);
        ByteWriter output(ByteWriter::Size(bytes.size() + 4ull * ends.size()));
        std::size_t cursor = 0;
        for (const auto end : ends) {
            output.Bytes(bytes.subspan(cursor, end - cursor - 8));
            output.Word(OBJECT_MARKER);
            output.Word(UINT32_MAX);
            output.Word(0);
            cursor = end;
        }
        output.Bytes(bytes.subspan(cursor));

        PortableValue result{value.type, std::move(output).Finish(), value.relocations};
        for (auto &relocation : result.relocations) {
            const auto inserted = std::upper_bound(ends.begin(), ends.end(), relocation.offset) - ends.begin();
            relocation.offset = ByteWriter::Size(relocation.offset + 4ull * inserted);
        }
        return result;
    }

private:
    static constexpr std::uint32_t OBJECT_MARKER = 0xbbbbbbbb;

    static std::vector<std::size_t> NullImportEnds(const PortableValue &value) {
        std::vector<std::size_t> ends;
        const auto bytes = std::span<const std::uint8_t>(value.bytes);
        ByteReader reader(bytes);
        NativeValueLayout::Visit(reader, value.type, [&](const auto &site) {
            if (site.kind != NativeValueLayout::ReferenceKind::IMPORT ||
                ByteReader(bytes.subspan(site.offset)).Word() != UINT32_MAX) {
                return;
            }
            if (std::ranges::any_of(value.relocations,
                                    [&](const auto &relocation) { return relocation.offset == site.offset; })) {
                return;
            }
            ends.push_back(site.offset + site.width);
        });
        reader.Finish();
        return ends;
    }
};

}
