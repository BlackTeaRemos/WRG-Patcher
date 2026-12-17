#pragma once

#include "MapValue.h"
#include "ValueChange.h"

namespace wrg::ndf::composition {

class SnapshotValue final {
public:
    static std::optional<ValueChange> Compare(const PortableValue *parent, const PortableValue *authored,
                                               unsigned depth = 0) {
        if (depth > 128) {
            throw std::runtime_error("Layer map nesting exceeds the format limit");
        }
        if (!authored) {
            return ValueChange{};
        }
        ValueChange result;
        if (parent) {
            if (*parent == *authored) {
                return std::nullopt;
            }
            if (__Rewire(*parent, *authored, result)) {
                return result;
            }
            const auto before = MapValue::Read(parent);
            const auto after = MapValue::Read(authored);
            if (before && after) {
                result.kind = ValueChange::Kind::Map;
                const auto previous = MapValue::IndexEntries(*before);
                const auto current = MapValue::IndexEntries(*after);
                for (const auto &[key, value] : current) {
                    const auto found = previous.find(key);
                    const auto *original = found == previous.end() ? nullptr : found->second;
                    auto change = Compare(original, value, depth + 1);
                    if (change) {
                        result.entries.emplace(*key, std::make_unique<ValueChange>(std::move(*change)));
                    }
                }
                for (const auto &entry : previous) {
                    if (!current.contains(entry.first)) {
                        result.entries.emplace(*entry.first, std::make_unique<ValueChange>());
                    }
                }
                if (result.entries.empty()) {
                    return std::nullopt;
                }
                return result;
            }
        }
        result.kind = ValueChange::Kind::Replace;
        result.replacement = *authored;
        return result;
    }

private:
    static bool __Rewire(const PortableValue &parent, const PortableValue &authored, ValueChange &result) {
        if (parent.type != authored.type || parent.bytes != authored.bytes ||
            parent.relocations.size() != authored.relocations.size()) {
            return false;
        }
        std::map<std::uint32_t, ObjectIdentity> changes;
        for (std::size_t index = 0; index < parent.relocations.size(); ++index) {
            const auto &before = parent.relocations[index];
            const auto &after = authored.relocations[index];
            if (before == after) {
                continue;
            }
            const auto *source = std::get_if<ObjectIdentity>(&before.target);
            const auto *fork = std::get_if<ObjectIdentity>(&after.target);
            if (!source || !fork || before.offset != after.offset ||
                source->kind != ObjectIdentity::Kind::VANILLA || fork->kind != ObjectIdentity::Kind::FORK ||
                source->origin != fork->origin) {
                return false;
            }
            changes.emplace(before.offset, *fork);
        }
        if (changes.empty()) {
            return false;
        }
        result.kind = ValueChange::Kind::Rewire;
        result.references = std::move(changes);
        return true;
    }
};

}
