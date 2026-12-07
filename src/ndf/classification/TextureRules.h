#pragma once

#include "../composition/model/Document.h"
#include "../composition/model/ValueComposer.h"
#include "../compatibility/native_pack/LayerPath.h"
#include <bit>
#include <cmath>
#include <optional>

namespace wrg::ndf::classification {

class TextureRules final {
public:
    static bool Path(const std::string &member) {
        if (member.empty()) {
            return false;
        }
        const auto path = LayerPath::Lower(LayerPath::Relative(member));
        return path.starts_with("pc/texturegroup/assets/3d/units/") && path.ends_with(".ndfbin");
    }

    static bool SameTemplate(const composition::Document &left, const composition::Document &right) {
        return left.native.header == right.native.header && left.native.sectionOrder == right.native.sectionOrder &&
               left.native.opaqueSections == right.native.opaqueSections;
    }

    static bool Document(const composition::Document &source) {
        if (source.objects.empty() || !source.exports.empty() || !source.originalImports.empty()) {
            return false;
        }
        for (const auto &name : source.classes) {
            if (!Class(name)) {
                return false;
            }
        }
        for (const auto &property : source.properties) {
            if (!Type(property.first, property)) {
                return false;
            }
        }
        for (const auto &[identity, object] : source.objects) {
            if (!Class(object.className)) {
                return false;
            }
            for (const auto &[property, value] : object.properties) {
                const auto type = Type(object.className, property);
                if (!type || *type != value.type || !Value(source, property, value)) {
                    return false;
                }
            }
        }
        return true;
    }

    static bool Layer(const composition::Document *pristine, const composition::LayerDelta &layer) {
        if (!Path(layer.path) || !layer.exports.empty() || (pristine && !Document(*pristine)) ||
            (!pristine && !layer.creation)) {
            return false;
        }
        try {
            composition::Document source = pristine ? *pristine : composition::Document{};
            source.classes.insert(layer.classes.begin(), layer.classes.end());
            source.properties.insert(layer.properties.begin(), layer.properties.end());
            for (const auto &[identity, change] : layer.objects) {
                if (change.deleted) {
                    source.objects.erase(identity);
                    continue;
                }
                auto &object = source.objects[identity];
                object.className = change.className;
                for (const auto &[property, edit] : change.properties) {
                    const auto found = object.properties.find(property);
                    const auto *before = found == object.properties.end() ? nullptr : &found->second;
                    const auto after = composition::ValueComposer::Apply(before, before, edit);
                    if (after) {
                        object.properties.insert_or_assign(property, *after);
                    } else {
                        object.properties.erase(property);
                    }
                }
            }
            return Document(source);
        } catch (const std::exception &) {
            return false;
        }
    }

private:
    static bool Class(const std::string &name) {
        return name == "TTextureSmallContainer" || name == "TNDFTextureSmallList" || name == "TTextureSmall" ||
               name == "TAutoTextureGroupObject" || name == "TFileDependencyList" || name == "TFileDependency";
    }

    static std::optional<std::uint32_t> Type(const std::string &name, const composition::LayerDelta::Property &key) {
        if (name != key.first) {
            return std::nullopt;
        }
        const auto &property = key.second;
        if ((name == "TTextureSmallContainer" && property == "TextureFileName") ||
            (name == "TTextureSmall" && property == "TexturePartFileName") ||
            (name == "TFileDependency" && property == "ShortFileName")) {
            return 0x1c;
        }
        if ((name == "TTextureSmallContainer" && property == "TextureSourceCarac") ||
            (name == "TAutoTextureGroupObject" && property == "SavedVersion") ||
            (name == "TFileDependency" && property == "FileIdString")) {
            return 7;
        }
        if ((name == "TTextureSmallContainer" && (property == "Width" || property == "Height")) ||
            (name == "TTextureSmall" && (property == "OriginalTGAWidth" || property == "OriginalTGAHeight"))) {
            return 3;
        }
        if ((name == "TNDFTextureSmallList" && property == "ContentList") ||
            (name == "TFileDependencyList" && property == "FileDependencies")) {
            return 0x11;
        }
        if (name == "TTextureSmall" &&
            (property == "AbsX" || property == "AbsY" || property == "MinU" || property == "MinV" ||
             property == "MaxU" || property == "MaxV" || property == "WidthPixel" || property == "HeightPixel")) {
            return 5;
        }
        if ((name == "TTextureSmall" && property == "ForceTextureSizeAwayFromPow2") ||
            (name == "TAutoTextureGroupObject" && property == "TextureGroupGenerated")) {
            return 0;
        }
        if ((name == "TTextureSmall" && property == "Container") ||
            (name == "TAutoTextureGroupObject" && property == "FileDependencyList")) {
            return 9;
        }
        return std::nullopt;
    }

    static bool Reference(const composition::Document &source, const composition::LayerDelta::Property &property,
                          const composition::PortableValue::Relocation &relocation, std::size_t offset) {
        const auto *identity = std::get_if<composition::ObjectIdentity>(&relocation.target);
        if (!identity || relocation.offset != offset) {
            return false;
        }
        const auto found = source.objects.find(*identity);
        if (found == source.objects.end()) {
            return false;
        }
        const char *target = property.second == "Container"            ? "TTextureSmallContainer"
                             : property.second == "ContentList"        ? "TTextureSmall"
                             : property.second == "FileDependencyList" ? "TFileDependencyList"
                             : property.second == "FileDependencies"   ? "TFileDependency"
                                                                       : "";
        return found->second.className == target;
    }

    static std::uint32_t Word(const std::vector<std::uint8_t> &bytes, std::size_t offset) {
        return static_cast<std::uint32_t>(bytes[offset]) | (static_cast<std::uint32_t>(bytes[offset + 1]) << 8) |
               (static_cast<std::uint32_t>(bytes[offset + 2]) << 16) |
               (static_cast<std::uint32_t>(bytes[offset + 3]) << 24);
    }

    static bool Value(const composition::Document &source, const composition::LayerDelta::Property &property,
                      const composition::PortableValue &value) {
        const auto &bytes = value.bytes;
        const auto &references = value.relocations;
        switch (value.type) {
        case 0:
            return bytes.size() == 1 && bytes[0] <= 1 && references.empty();
        case 3:
            return bytes.size() == 4 && references.empty();
        case 5:
            return bytes.size() == 4 && references.empty() && std::isfinite(std::bit_cast<float>(Word(bytes, 0)));
        case 7:
        case 0x1c:
            return bytes.size() == 4 && Word(bytes, 0) == 0 && references.size() == 1 && references[0].offset == 0 &&
                   std::holds_alternative<std::string>(references[0].target);
        case 9:
            return bytes.size() == 12 && Word(bytes, 0) == 0xbbbbbbbb && Word(bytes, 4) == 0 && Word(bytes, 8) == 0 &&
                   references.size() == 1 && Reference(source, property, references[0], 4);
        case 0x11: {
            if (bytes.size() < 4) {
                return false;
            }
            const auto count = Word(bytes, 0);
            if (count != (bytes.size() - 4) / 16 || (bytes.size() - 4) % 16 || references.size() != count) {
                return false;
            }
            for (std::size_t index = 0; index < count; ++index) {
                const auto offset = 4 + index * 16;
                if (Word(bytes, offset) != 9 || Word(bytes, offset + 4) != 0xbbbbbbbb || Word(bytes, offset + 8) != 0 ||
                    Word(bytes, offset + 12) != 0 || !Reference(source, property, references[index], offset + 8)) {
                    return false;
                }
            }
            return true;
        }
        default:
            return false;
        }
    }
};

}
