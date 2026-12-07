#pragma once

#include "PropertyRules.h"
#include "../composition/wire/ByteWriter.h"
#include "../../extensions/trust/Sha256.h"

namespace wrg::ndf::classification {

class DocumentProjection final {
public:
    using Digest = std::array<std::uint8_t, 32>;
    using Ordinals = std::map<composition::ObjectIdentity, std::uint32_t>;
    using ImportNames = std::set<composition::PortableValue::Name>;

    struct Analysis {
        Ordinals ordinals;
        ImportNames imports;
        std::uint32_t dependencies = 0;
        Digest structure{};
        Digest gameplay{};
        Digest strictGameplay{};
    };

    static Analysis Analyze(const composition::Document &document, bool emitted = false) {
        Analysis result;
        result.ordinals = ObjectOrdinals(document);
        result.dependencies = PropertyRules::Dependencies(document, emitted);
        result.imports = Imports(document, emitted);
        HashWriter permissive, strict, structure;
        JoinedWriter gameplay(permissive, strict);
        JoinedWriter common(gameplay, structure);
        gameplay.RawText(std::string_view{"WGRD-GAMEPLAY-NDF\0", 18});
        gameplay.Word(3);
        structure.RawText("WGRD-GAMEPLAY-STRUCTURE/V2");
        Metadata(common, document);
        common.Word(composition::ByteWriter::Size(document.objects.size()));
        for (const auto &[identity, object] : document.objects) {
            common.Text(object.className);
            gameplay.Word(composition::ByteWriter::Size(object.properties.size()));
            for (const auto &[key, value] : object.properties) {
                gameplay.Text(key.first);
                gameplay.Text(key.second);
                if (PropertyRules::Neutral(object.className, key, value, result.dependencies)) {
                    Value(permissive, value, result.ordinals, true);
                    Value(strict, value, result.ordinals, false);
                } else {
                    Value(gameplay, value, result.ordinals, false);
                }
            }
        }
        Bindings(common, document, result.ordinals);
        gameplay.Word(composition::ByteWriter::Size(result.imports.size()));
        for (const auto &name : result.imports) {
            Name(gameplay, name);
        }
        result.structure = structure.Finish();
        result.gameplay = permissive.Finish();
        result.strictGameplay = strict.Finish();
        return result;
    }

    static Ordinals ObjectOrdinals(const composition::Document &document) {
        Ordinals result;
        for (const auto &[identity, object] : document.objects) {
            result.emplace(identity, composition::ByteWriter::Size(result.size()));
        }
        return result;
    }

    static bool EqualValue(const composition::PortableValue &before, const composition::PortableValue &after,
                           const Ordinals &beforeIds, const Ordinals &afterIds) {
        if (before.type != after.type || before.bytes != after.bytes ||
            before.relocations.size() != after.relocations.size()) {
            return false;
        }
        for (std::size_t index = 0; index < before.relocations.size(); ++index) {
            const auto &left = before.relocations[index];
            const auto &right = after.relocations[index];
            if (left.offset != right.offset || left.target.index() != right.target.index()) {
                return false;
            }
            if (const auto *identity = std::get_if<composition::ObjectIdentity>(&left.target)) {
                if (beforeIds.at(*identity) != afterIds.at(std::get<composition::ObjectIdentity>(right.target))) {
                    return false;
                }
            } else if (left.target != right.target) {
                return false;
            }
        }
        return true;
    }

    static Digest CopyShape(const composition::Document &document, const composition::Document::Object &object) {
        HashWriter writer;
        writer.RawText("WGRD-GAMEPLAY-COPY-SHAPE/V1");
        writer.Text(object.className);
        writer.Word(composition::ByteWriter::Size(object.properties.size()));
        for (const auto &[key, value] : object.properties) {
            writer.Text(key.first);
            writer.Text(key.second);
            writer.Word(value.type);
            Blob(writer, value.bytes);
            writer.Word(composition::ByteWriter::Size(value.relocations.size()));
            for (const auto &relocation : value.relocations) {
                writer.Word(relocation.offset);
                const std::array<std::uint8_t, 1> kind{static_cast<std::uint8_t>(relocation.target.index())};
                writer.Bytes(kind);
                if (const auto *identity = std::get_if<composition::ObjectIdentity>(&relocation.target)) {
                    writer.Text(document.objects.at(*identity).className);
                } else if (const auto *text = std::get_if<std::string>(&relocation.target)) {
                    writer.Text(*text);
                } else {
                    Name(writer, std::get<composition::PortableValue::Name>(relocation.target));
                }
            }
        }
        return writer.Finish();
    }

    static ImportNames Imports(const composition::Document &document, bool emitted) {
        ImportNames result;
        if (!emitted) {
            for (const auto &[index, name] : document.originalImports) {
                result.insert(name);
            }
            return result;
        }
        for (const auto &[identity, object] : document.objects) {
            for (const auto &[key, value] : object.properties) {
                for (const auto &relocation : value.relocations) {
                    if (const auto *name = std::get_if<composition::PortableValue::Name>(&relocation.target)) {
                        result.insert(*name);
                    }
                }
            }
        }
        return result;
    }

private:
    class HashWriter final {
    public:
        void Bytes(std::span<const std::uint8_t> bytes) {
            if (!bytes.empty()) {
                _hash.Update(bytes);
            }
        }

        void RawText(std::string_view text) {
            Bytes({reinterpret_cast<const std::uint8_t *>(text.data()), text.size()});
        }

        void Word(std::uint32_t value) {
            std::array<std::uint8_t, 4> bytes{};
            composition::ByteWriter::SetWord(bytes, 0, value);
            Bytes(bytes);
        }

        void Text(std::string_view text) {
            Word(composition::ByteWriter::Size(text.size()));
            RawText(text);
        }

        Digest Finish() { return _hash.Finish(); }

    private:
        Sha256 _hash;
    };

    template <typename Left, typename Right> class JoinedWriter final {
    public:
        JoinedWriter(Left &left, Right &right) : _left(left), _right(right) {}

        void Bytes(std::span<const std::uint8_t> bytes) {
            _left.Bytes(bytes);
            _right.Bytes(bytes);
        }

        void RawText(std::string_view text) {
            Bytes({reinterpret_cast<const std::uint8_t *>(text.data()), text.size()});
        }

        void Word(std::uint32_t value) {
            std::array<std::uint8_t, 4> bytes{};
            composition::ByteWriter::SetWord(bytes, 0, value);
            Bytes(bytes);
        }

        void Text(std::string_view text) {
            Word(composition::ByteWriter::Size(text.size()));
            RawText(text);
        }

    private:
        Left &_left;
        Right &_right;
    };

    template <typename Writer> static void Blob(Writer &writer, std::span<const std::uint8_t> bytes) {
        writer.Word(composition::ByteWriter::Size(bytes.size()));
        writer.Bytes(bytes);
    }

    template <typename Writer> static void Name(Writer &writer, const composition::PortableValue::Name &name) {
        writer.Word(composition::ByteWriter::Size(name.size()));
        for (const auto &part : name) {
            writer.Text(part);
        }
    }

    static std::vector<std::string> SectionOrder(const composition::Document &document) {
        bool imports = false;
        bool tokens = false;
        for (const auto &[identity, object] : document.objects) {
            for (const auto &[key, value] : object.properties) {
                for (const auto &relocation : value.relocations) {
                    if (const auto *name = std::get_if<composition::PortableValue::Name>(&relocation.target)) {
                        imports = true;
                        tokens |= !name->empty();
                    }
                }
            }
        }
        for (const auto &[name, identity] : document.exports) {
            tokens |= !name.empty();
        }
        auto result = document.native.sectionOrder;
        const auto append = [&](const char *tag, bool needed) {
            if (needed && std::find(result.begin(), result.end(), tag) == result.end()) {
                result.emplace_back(tag);
            }
        };
        append("TRAN", tokens);
        append("IMPR", imports);
        append("EXPR", !document.exports.empty());
        append("TOPO", !document.topology.empty());
        return result;
    }

    template <typename Writer> static void Metadata(Writer &writer, const composition::Document &document) {
        auto header = document.native.header;
        if (header.size() != 40) {
            throw std::runtime_error("Invalid gameplay projection NDF header");
        }
        std::fill(header.begin() + 12, header.begin() + 20, 0);
        std::fill(header.begin() + 32, header.begin() + 36, 0);
        Blob(writer, header);
        const auto sectionOrder = SectionOrder(document);
        writer.Word(composition::ByteWriter::Size(sectionOrder.size()));
        for (const auto &tag : sectionOrder) {
            writer.Text(tag);
        }
        writer.Word(composition::ByteWriter::Size(document.native.opaqueSections.size()));
        for (const auto &[tag, bytes] : document.native.opaqueSections) {
            writer.Text(tag);
            if (tag == "CHNK") {
                if (bytes.size() < 8) {
                    throw std::runtime_error("Invalid gameplay projection CHNK section");
                }
                writer.Word(composition::ByteWriter::Size(bytes.size()));
                writer.Bytes(std::span<const std::uint8_t>(bytes).first(4));
                writer.Word(0);
                writer.Bytes(std::span<const std::uint8_t>(bytes).subspan(8));
            } else {
                Blob(writer, bytes);
            }
        }
        writer.Word(composition::ByteWriter::Size(document.classes.size()));
        for (const auto &name : document.classes) {
            writer.Text(name);
        }
        writer.Word(composition::ByteWriter::Size(document.properties.size()));
        for (const auto &[owner, name] : document.properties) {
            writer.Text(owner);
            writer.Text(name);
        }
    }

    template <typename Writer>
    static void Bindings(Writer &writer, const composition::Document &document, const Ordinals &indices) {
        writer.Word(composition::ByteWriter::Size(document.exports.size()));
        for (const auto &[name, target] : document.exports) {
            Name(writer, name);
            writer.Word(indices.at(target));
        }
        writer.Word(composition::ByteWriter::Size(document.topology.size()));
        for (const auto &identity : document.topology) {
            writer.Word(indices.at(identity));
        }
    }

    template <typename Writer>
    static void Value(Writer &writer, const composition::PortableValue &value, const Ordinals &indices, bool neutral) {
        writer.Word(value.type);
        if (neutral) {
            constexpr std::array<std::uint8_t, 8> EMPTY_TOKEN{};
            Blob(writer, EMPTY_TOKEN);
        } else {
            Blob(writer, value.bytes);
        }
        writer.Word(composition::ByteWriter::Size(value.relocations.size()));
        for (const auto &relocation : value.relocations) {
            writer.Word(relocation.offset);
            const std::array<std::uint8_t, 1> kind{static_cast<std::uint8_t>(relocation.target.index())};
            writer.Bytes(kind);
            if (const auto *identity = std::get_if<composition::ObjectIdentity>(&relocation.target)) {
                writer.Word(indices.at(*identity));
            } else if (const auto *text = std::get_if<std::string>(&relocation.target)) {
                writer.Text(*text);
            } else {
                Name(writer, std::get<composition::PortableValue::Name>(relocation.target));
            }
        }
    }
};

}
