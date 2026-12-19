#pragma once

#include "PortableValue.h"
#include "../wire/NativeValueLayout.h"
#include "../wire/ByteWriter.h"
#include <algorithm>
#include <optional>
#include <map>
#include <set>

namespace wrg::ndf::composition {

class MapValue final {
public:
    using Entries = std::vector<std::pair<PortableValue, PortableValue>>;

    struct KeyLess {
        bool operator()(const PortableValue* left, const PortableValue* right) const { return *left < *right; }
    };

    using Index = std::map<const PortableValue*, const PortableValue*, KeyLess>;

    static Index IndexEntries(const Entries& entries) {
        Index result;
        for (const auto& [key, value] : entries) {
            result.emplace(&key, &value);
        }
        return result;
    }

    static std::optional<Entries> Read(const PortableValue* value) {
        if (!value || value->type != 0x12) {
            return std::nullopt;
        }
        ByteReader reader(value->bytes);
        auto count = reader.Count(10);
        Entries entries;
        entries.reserve(count);
        std::set<const PortableValue*, KeyLess> keys;
        for (std::size_t index = 0; index < count; ++index) {
            auto key = ReadValue(*value, reader);
            auto item = ReadValue(*value, reader);
            entries.emplace_back(std::move(key), std::move(item));
            if (!keys.insert(&entries.back().first).second) {
                return std::nullopt;
            }
        }
        reader.Finish();
        return entries;
    }

    static PortableValue Write(const Entries& entries) {
        ByteWriter output;
        output.Word(ByteWriter::Size(entries.size()));
        PortableValue result;
        result.type = 0x12;
        for (const auto& [key, item] : entries) {
            for (const auto* value : {&key, &item}) {
                output.Word(value->type);
                auto start = output.Position();
                output.Bytes(value->bytes);
                for (auto relocation : value->relocations) {
                    relocation.offset = ByteWriter::Size(start + relocation.offset);
                    result.relocations.push_back(std::move(relocation));
                }
            }
        }
        result.bytes = std::move(output).Finish();
        return result;
    }

private:
    static PortableValue ReadValue(const PortableValue& source, ByteReader& reader) {
        PortableValue result;
        result.type = reader.Word();
        const auto start = reader.Position();
        NativeValueLayout::Visit(reader, result.type, [](auto) {});
        const auto end = reader.Position();
        auto bytes = std::span<const std::uint8_t>(source.bytes).subspan(start, end - start);
        result.bytes.assign(bytes.begin(), bytes.end());
        auto entry = std::lower_bound(source.relocations.begin(), source.relocations.end(), start,
            [](const auto& relocation, auto offset) { return relocation.offset < offset; });
        for (; entry != source.relocations.end() && entry->offset < end; ++entry) {
            result.relocations.push_back({ByteWriter::Size(entry->offset - start), entry->target});
        }
        return result;
    }
};

}
