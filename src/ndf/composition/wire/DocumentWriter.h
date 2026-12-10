#pragma once

#include "ReferenceTree.h"
#include "NullImportCanonicalizer.h"
#include "../model/Document.h"

namespace wrg::ndf::composition {

class DocumentWriter final {
public:
    enum class Purpose { MATERIALIZATION, STAGE_IDENTITY };

    static std::vector<std::uint8_t> Write(const Document &document, Purpose purpose = Purpose::MATERIALIZATION) {
        const auto layout = Prepare(document, purpose);
        auto sections = document.native.opaqueSections;
        auto order = document.native.sectionOrder;
        sections["OBJE"] = Objects(document, layout);
        sections["CLAS"] = Strings(layout.classOrder);
        sections["STRG"] = Strings(layout.strings);
        sections["TRAN"] = Strings(layout.tokens);
        sections["EXPR"] = ReferenceTree::Write(layout.exports, layout.tokenIds);
        sections["IMPR"] = ReferenceTree::Write(layout.importIds, layout.tokenIds);
        ByteWriter propertyTable(PropertySize(document)), topology(ByteWriter::Size(document.topology.size() * 4ull));
        for (const auto &[owner, name] : layout.propertyOrder) {
            propertyTable.Text(name);
            propertyTable.Word(layout.classes.at(owner));
        }
        for (const auto &root : document.topology) {
            topology.Word(layout.objects.at(root).first);
        }
        sections["PROP"] = std::move(propertyTable).Finish();
        sections["TOPO"] = std::move(topology).Finish();
        if (auto chunk = sections.find("CHNK"); chunk != sections.end()) {
            ByteWriter::SetWord(chunk->second, 4, ByteWriter::Size(layout.objects.size()));
        }
        for (const char *tag : {"TRAN", "IMPR", "EXPR", "TOPO"}) {
            if (!sections.at(tag).empty() && std::find(order.begin(), order.end(), tag) == order.end()) {
                order.emplace_back(tag);
            }
        }
        return Package(document.native.header, order, sections);
    }

    static void Validate(const Document &document) {
        const auto layout = Prepare(document);
        std::map<std::string, std::uint64_t> sizes;
        for (const auto &[tag, bytes] : document.native.opaqueSections) {
            sizes.emplace(tag, bytes.size());
        }
        sizes["OBJE"] = ObjectsSize(document, layout);
        sizes["CLAS"] = StringsSize(document.classes);
        sizes["STRG"] = StringsSize(layout.strings);
        sizes["TRAN"] = StringsSize(layout.tokens);
        sizes["EXPR"] = ReferenceTree::Measure(layout.exports);
        sizes["IMPR"] = ReferenceTree::Measure(layout.importIds);
        sizes["PROP"] = PropertySize(document);
        sizes["TOPO"] = ByteWriter::Size(document.topology.size() * 4ull);
        for (const auto &[identity, object] : document.objects) {
            for (const auto &[key, value] : object.properties) {
                layout.properties.at(key);
                Relocate(layout.Value(value), layout, [](auto, auto) {});
            }
        }
        for (const auto &[owner, name] : document.properties) {
            layout.classes.at(owner);
        }
        for (const auto &root : document.topology) {
            layout.objects.at(root);
        }
        if (auto chunk = sizes.find("CHNK"); chunk != sizes.end() && chunk->second < 8) {
            throw std::runtime_error("NDF word is outside the output");
        }
        auto order = document.native.sectionOrder;
        for (const char *tag : {"TRAN", "IMPR", "EXPR", "TOPO"}) {
            if (sizes.at(tag) && std::find(order.begin(), order.end(), tag) == order.end()) {
                order.emplace_back(tag);
            }
        }
        ByteWriter::Size(order.size());
        std::uint64_t length = document.native.header.size() + 8ull;
        for (const auto &tag : order) {
            length += sizes.at(tag) + tag.size() + 20;
        }
        ByteWriter::Size(length);
        if (length < 36) {
            throw std::runtime_error("NDF word is outside the output");
        }
    }

private:
    struct Layout {
        std::vector<std::string> classOrder;
        std::vector<LayerDelta::Property> propertyOrder;
        std::map<std::string, std::uint32_t> classes;
        std::map<LayerDelta::Property, std::uint32_t> properties;
        std::map<ObjectIdentity, std::pair<std::uint32_t, std::uint32_t>> objects;
        std::set<std::string> strings;
        std::set<std::string> tokens;
        std::map<PortableValue::Name, std::uint32_t> exports;
        std::map<std::string, std::uint32_t> stringIds;
        std::map<PortableValue::Name, std::uint32_t> importIds;
        std::map<std::string, std::uint32_t> tokenIds;

        void Canonicalize(const PortableValue &value) {
            if (auto canonical = NullImportCanonicalizer::Canonicalize(value)) {
                _canonicalValues.emplace(&value, std::move(*canonical));
            }
        }

        const PortableValue &Value(const PortableValue &value) const {
            const auto found = _canonicalValues.find(&value);
            return found == _canonicalValues.end() ? value : found->second;
        }

    private:
        std::map<const PortableValue *, PortableValue> _canonicalValues;
    };

    static Layout Prepare(const Document &document, Purpose purpose = Purpose::MATERIALIZATION) {
        Layout result;
        result.classOrder = document.ClassOrder();
        result.propertyOrder = document.PropertyOrder();
        result.classes = Indices(result.classOrder);
        result.properties = Indices(result.propertyOrder);
        std::set<PortableValue::Name> imports;
        for (const auto &[identity, object] : document.objects) {
            result.objects.emplace(
                identity, std::make_pair(ByteWriter::Size(result.objects.size()), result.classes.at(object.className)));
            for (const auto &[key, value] : object.properties) {
                if (purpose == Purpose::MATERIALIZATION) {
                    result.Canonicalize(value);
                }
                for (const auto &relocation : value.relocations) {
                    if (const auto *text = std::get_if<std::string>(&relocation.target)) {
                        result.strings.insert(*text);
                    } else if (const auto *name = std::get_if<PortableValue::Name>(&relocation.target)) {
                        imports.insert(*name);
                        result.tokens.insert(name->begin(), name->end());
                    }
                }
            }
        }
        std::set<ObjectIdentity> exported;
        for (const auto &[name, identity] : document.exports) {
            if (!exported.insert(identity).second) {
                throw std::runtime_error("Native NDF registers at most one export per object");
            }
            result.exports.emplace(name, result.objects.at(identity).first);
            result.tokens.insert(name.begin(), name.end());
        }
        result.stringIds = Indices(result.strings);
        result.importIds = Indices(imports);
        result.tokenIds = Indices(result.tokens);
        return result;
    }

    template <typename Items>
    static auto Indices(const Items &items) -> std::map<typename Items::value_type, std::uint32_t> {
        std::map<typename Items::value_type, std::uint32_t> result;
        for (const auto &item : items) {
            result.emplace(item, ByteWriter::Size(result.size()));
        }
        return result;
    }

    template <typename Strings> static std::uint32_t StringsSize(const Strings &values) {
        std::uint64_t length = 0;
        for (const auto &value : values) {
            length += 4ull + ByteWriter::Size(value.size());
        }
        return ByteWriter::Size(length);
    }

    static std::uint32_t PropertySize(const Document &document) {
        std::uint64_t length = 0;
        for (const auto &[owner, name] : document.properties) {
            length += 8ull + ByteWriter::Size(name.size());
        }
        return ByteWriter::Size(length);
    }

    static std::uint32_t ObjectsSize(const Document &document, const Layout &layout) {
        std::uint64_t length = document.objects.size() * 8ull;
        for (const auto &[identity, object] : document.objects) {
            for (const auto &[key, value] : object.properties) {
                length += 8ull + layout.Value(value).bytes.size();
            }
        }
        return ByteWriter::Size(length);
    }

    template <typename Items> static std::vector<std::uint8_t> Strings(const Items &values) {
        ByteWriter writer(StringsSize(values));
        for (const auto &value : values) {
            writer.Text(value);
        }
        return std::move(writer).Finish();
    }

    template <typename Patch> static void Relocate(const PortableValue &value, const Layout &layout, Patch &&patch) {
        for (const auto &relocation : value.relocations) {
            const auto offset = relocation.offset;
            const auto width = std::holds_alternative<ObjectIdentity>(relocation.target) ? 8u : 4u;
            if (offset > value.bytes.size() || value.bytes.size() - offset < width) {
                throw std::runtime_error("NDF word is outside the output");
            }
            if (const auto *target = std::get_if<ObjectIdentity>(&relocation.target)) {
                const auto [objectId, classId] = layout.objects.at(*target);
                patch(offset, objectId);
                patch(static_cast<std::size_t>(offset) + 4, classId);
            } else if (const auto *name = std::get_if<PortableValue::Name>(&relocation.target)) {
                patch(offset, layout.importIds.at(*name));
            } else {
                patch(offset, layout.stringIds.at(std::get<std::string>(relocation.target)));
            }
        }
    }

    static std::vector<std::uint8_t> Objects(const Document &document, const Layout &layout) {
        ByteWriter output(ObjectsSize(document, layout));
        for (const auto &[identity, object] : document.objects) {
            output.Word(layout.objects.at(identity).second);
            for (const auto *entry : object.properties.WireOrder()) {
                const auto &[key, source] = *entry;
                const auto &value = layout.Value(source);
                output.Word(layout.properties.at(key));
                output.Word(value.type);
                const auto start = output.Position();
                output.Bytes(value.bytes);
                Relocate(value, layout,
                         [&](std::size_t offset, std::uint32_t word) { output.Patch(start + offset, word); });
            }
            output.Word(0xabababab);
        }
        return std::move(output).Finish();
    }

    static std::vector<std::uint8_t> Package(std::span<const std::uint8_t> header,
                                             const std::vector<std::string> &order,
                                             const std::map<std::string, std::vector<std::uint8_t>> &sections) {
        std::uint64_t length = header.size() + 8ull;
        std::uint64_t tableLength = 8;
        for (const auto &tag : order) {
            length += sections.at(tag).size() + tag.size() + 20ull;
            tableLength += tag.size() + 20ull;
        }
        ByteWriter output(ByteWriter::Size(length)), table(ByteWriter::Size(tableLength));
        output.Bytes(header);
        table.RawText("TOC0");
        table.Word(ByteWriter::Size(order.size()));
        for (const auto &tag : order) {
            const auto &bytes = sections.at(tag);
            table.RawText(tag);
            table.Word(0);
            table.LargeWord(output.Position());
            table.LargeWord(bytes.size());
            output.Bytes(bytes);
        }
        const auto tableOffset = ByteWriter::Size(output.Position());
        output.Bytes(std::move(table).Finish());
        output.Patch(12, 0);
        output.Patch(16, tableOffset);
        output.Patch(32, ByteWriter::Size(output.Position()));
        return std::move(output).Finish();
    }
};

}
