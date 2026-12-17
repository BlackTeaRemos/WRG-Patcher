#pragma once

#include "NativeValueLayout.h"
#include "../model/LayerDelta.h"

#include <algorithm>
#include <string_view>

namespace wrg::ndf::composition {

class LayerDeltaReader final {
public:
    static LayerDelta Decode(std::span<const std::uint8_t> bytes) {
        if (bytes.size() > 512u * 1024u * 1024u) {
            throw std::runtime_error("NDF delta exceeds the size limit");
        }
        ByteReader reader(bytes);
        if (reader.Text(8) != std::string_view("WGRDNDL\0", 8)) {
            throw std::runtime_error("Unsupported NDF delta format");
        }
        LayerDelta result;
        result.format = reader.Word();
        if (result.format != 1 && result.format != 2) {
            throw std::runtime_error("Unsupported NDF delta format");
        }
        if (result.format == 2) {
            result.declaredBaseline.emplace();
            std::ranges::copy(reader.Read(32), result.declaredBaseline->begin());
        }
        result.path = reader.Text();
        result.modId = reader.Text();
        if (result.path.empty() || result.path.size() > 4096 || result.modId.empty()) {
            throw std::runtime_error("Invalid NDF delta identity or member path");
        }
        if (reader.Boolean()) {
            result.baseline.emplace();
            auto digest = reader.Read(result.baseline->size());
            std::ranges::copy(digest, result.baseline->begin());
        } else {
            result.creation = ReadTemplate(reader);
        }

        for (std::size_t count = reader.Count(4); count; --count) {
            RequireUnique(result.classes.insert(reader.Text()).second);
        }
        for (std::size_t count = reader.Count(8); count; --count) {
            RequireUnique(result.properties.insert(ReadProperty(reader)).second);
        }
        for (std::size_t count = reader.Count(6); count; --count) {
            auto identity = ReadIdentity(reader);
            LayerDelta::ObjectChange object;
            object.deleted = !reader.Boolean();
            if (object.deleted) {
                if (!result.baseline || (result.format == 1 && identity.kind != ObjectIdentity::Kind::VANILLA)) {
                    throw std::runtime_error("Only exact-baseline objects can be deleted");
                }
            } else {
                if ((result.format == 1 && identity.kind == ObjectIdentity::Kind::ADDED &&
                     identity.owner != result.modId) ||
                    (identity.kind != ObjectIdentity::Kind::ADDED && !result.baseline)) {
                    throw std::runtime_error("NDF delta claims an object it does not own");
                }
                object.className = reader.Text();
                for (std::size_t count = reader.Count(9); count; --count) {
                    auto property = ReadProperty(reader);
                    RequireUnique(object.properties.emplace(std::move(property), ReadChange(reader, 0)).second);
                }
            }
            RequireUnique(result.objects.emplace(std::move(identity), std::move(object)).second);
        }
        for (std::size_t count = reader.Count(5); count; --count) {
            auto name = ReadName(reader);
            std::optional<ObjectIdentity> identity;
            if (reader.Boolean()) {
                identity = ReadIdentity(reader);
            }
            RequireUnique(result.exports.emplace(std::move(name), std::move(identity)).second);
        }
        for (std::size_t count = reader.Count(6); count; --count) {
            auto identity = ReadIdentity(reader);
            RequireUnique(result.topology.emplace(std::move(identity), reader.Boolean()).second);
        }
        reader.Finish();
        return result;
    }

private:
    static bool ModIdCharacter(char value) noexcept {
        return (value >= 'a' && value <= 'z') || (value >= 'A' && value <= 'Z') || (value >= '0' && value <= '9') ||
               value == '_' || value == '-' || value == '.';
    }

    static void RequireUnique(bool added) {
        if (!added) {
            throw std::runtime_error("Duplicate NDF delta record");
        }
    }

public:
    static ObjectIdentity ReadIdentity(ByteReader &reader) {
        switch (reader.Byte()) {
        case 0:
            return ObjectIdentity::Vanilla(reader.Word());
        case 1: {
            auto owner = reader.Text();
            auto local = reader.Text();
            if (owner.empty() || local.empty()) {
                throw std::runtime_error("Empty added NDF object identity");
            }
            return {ObjectIdentity::Kind::ADDED, std::move(owner), std::move(local), 0};
        }
        case 2: {
            auto scope = reader.Text();
            if (scope.empty()) {
                throw std::runtime_error("Empty scoped NDF object identity");
            }
            return {ObjectIdentity::Kind::FORK, std::move(scope), {}, reader.Word()};
        }
        default:
            throw std::runtime_error("Unknown NDF object identity type");
        }
    }

private:
    static PortableValue::Name ReadName(ByteReader &reader) {
        auto count = reader.Count(4);
        if (count > 256) {
            throw std::runtime_error("NDF reference path exceeds the depth limit");
        }
        PortableValue::Name name;
        for (; count; --count) {
            name.push_back(reader.Text());
        }
        return name;
    }

    static LayerDelta::Property ReadProperty(ByteReader &reader) {
        auto owner = reader.Text();
        return {std::move(owner), reader.Text()};
    }

    static PortableValue ReadValue(ByteReader &reader) {
        PortableValue value;
        value.type = reader.Word();
        value.bytes = reader.Blob();
        for (std::size_t count = reader.Count(9); count; --count) {
            const auto offset = reader.Word();
            switch (reader.Byte()) {
            case 0:
                value.relocations.push_back({offset, ReadIdentity(reader)});
                break;
            case 1:
                value.relocations.push_back({offset, reader.Text()});
                break;
            case 2:
                value.relocations.push_back({offset, ReadName(reader)});
                break;
            default:
                throw std::runtime_error("Invalid NDF delta relocation");
            }
        }
        ByteReader payload(value.bytes);
        std::size_t index = 0;
        NativeValueLayout::Visit(payload, value.type, [&](const auto &site) {
            using Kind = NativeValueLayout::ReferenceKind;
            ByteReader words(std::span<const std::uint8_t>(value.bytes).subspan(site.offset));
            if (index < value.relocations.size() && value.relocations[index].offset == site.offset) {
                const auto expectedKind = site.kind == Kind::OBJECT ? 0u : site.kind == Kind::STRING ? 1u : 2u;
                if (value.relocations[index].target.index() != expectedKind ||
                    !std::ranges::all_of(words.Read(site.width), [](auto byte) { return byte == 0; })) {
                    throw std::runtime_error("NDF relocation does not match its native reference slot");
                }
                ++index;
            } else if (site.kind == Kind::STRING || words.Word() != UINT32_MAX) {
                throw std::runtime_error("NDF value contains an unresolved native reference");
            }
        });
        payload.Finish();
        if (index != value.relocations.size()) {
            throw std::runtime_error("NDF relocations are duplicated, unordered, or out of range");
        }
        return value;
    }

    static ValueChange ReadChange(ByteReader &reader, unsigned depth) {
        if (depth > 128) {
            throw std::runtime_error("NDF delta map exceeds the depth limit");
        }
        ValueChange result;
        result.kind = static_cast<ValueChange::Kind>(reader.Byte());
        switch (result.kind) {
        case ValueChange::Kind::Remove:
            break;
        case ValueChange::Kind::Replace:
            result.replacement = ReadValue(reader);
            break;
        case ValueChange::Kind::Map:
            for (std::size_t count = reader.Count(13); count; --count) {
                auto key = ReadValue(reader);
                auto change = std::make_unique<ValueChange>(ReadChange(reader, depth + 1));
                RequireUnique(result.entries.emplace(std::move(key), std::move(change)).second);
            }
            if (result.entries.empty()) {
                throw std::runtime_error("Empty NDF map change");
            }
            break;
        case ValueChange::Kind::Rewire:
            for (std::size_t count = reader.Count(13); count; --count) {
                const auto offset = reader.Word();
                auto target = ReadIdentity(reader);
                if (target.kind != ObjectIdentity::Kind::FORK) {
                    throw std::runtime_error("NDF rewiring requires a scoped object");
                }
                RequireUnique(result.references.emplace(offset, std::move(target)).second);
            }
            if (result.references.empty()) {
                throw std::runtime_error("Empty NDF reference change");
            }
            break;
        default:
            throw std::runtime_error("Unknown NDF property change type");
        }
        return result;
    }

    static NativeTemplate ReadTemplate(ByteReader &reader) {
        NativeTemplate result;
        result.header = reader.Blob();
        if (result.header.size() != 40 ||
            std::string_view(reinterpret_cast<const char *>(result.header.data()), 4) != "EUG0" ||
            std::string_view(reinterpret_cast<const char *>(result.header.data() + 8), 4) != "CNDF") {
            throw std::runtime_error("Invalid NDF template header");
        }
        std::set<std::string> seen;
        for (std::size_t count = reader.Count(8); count; --count) {
            auto tag = reader.Text();
            if (tag.size() != 4 || !std::ranges::all_of(tag, [](char value) {
                    return ModIdCharacter(value) && value != '_' && value != '-' && value != '.';
                })) {
                throw std::runtime_error("Invalid NDF template section name");
            }
            RequireUnique(seen.insert(tag).second);
            result.sectionOrder.push_back(std::move(tag));
        }
        for (auto tag : {"OBJE", "CLAS", "PROP", "STRG"}) {
            if (!seen.contains(tag)) {
                throw std::runtime_error("NDF template is missing a required section");
            }
        }
        for (std::size_t count = reader.Count(12); count; --count) {
            auto tag = reader.Text();
            auto data = reader.Blob();
            if (!seen.contains(tag) || (tag == "CHNK" && data.size() < 8) ||
                (tag != "CHNK" && (!data.empty() || tag == "OBJE" || tag == "CLAS" || tag == "PROP" || tag == "STRG" ||
                                   tag == "TRAN" || tag == "EXPR" || tag == "IMPR" || tag == "TOPO"))) {
                throw std::runtime_error("Invalid opaque NDF template section");
            }
            RequireUnique(result.opaqueSections.emplace(std::move(tag), std::move(data)).second);
        }
        return result;
    }
};

}
