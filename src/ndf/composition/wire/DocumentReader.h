#pragma once

#include "NativeValueLayout.h"
#include "ReferenceTree.h"
#include "../model/Document.h"
#include <iterator>

namespace wrg::ndf::composition {

class DocumentReader final {
public:
    static Document Read(std::span<const std::uint8_t> bytes) {
        return ReadIndexed(bytes, [](auto objects, const auto &classes, const auto &properties,
                                     const auto &strings, const auto &imports, Document &result) {
            ReadObjects(objects, classes, properties, strings, imports, result);
            return result.objects.size();
        });
    }

    template <typename Visitor>
    static Document ReadIndexed(std::span<const std::uint8_t> bytes, Visitor &&visit) {
        ByteReader header(bytes.first((std::min)(bytes.size(), std::size_t{40})));
        if (header.Text(4) != "EUG0") {
            throw std::runtime_error("Invalid native NDF signature");
        }
        header.Read(4);
        if (header.Text(4) != "CNDF" || header.Word() != 0) {
            throw std::runtime_error("NDF reader requires an uncompressed native document");
        }
        const auto table = header.Word();
        header.Read(12);
        header.Read(4);
        if (table < 40 || table > bytes.size()) {
            throw std::runtime_error("Invalid native NDF extent");
        }
        header.Read(4);
        Document result;
        result.native.header.assign(bytes.begin(), bytes.begin() + 40);
        ByteWriter::SetWord(result.native.header, 16, 0);
        ByteWriter::SetWord(result.native.header, 32, 0);
        const auto sections = ReadSections(bytes, table, result.native);
        auto classes = ReadStrings(sections.at("CLAS"));
        auto strings = ReadStrings(sections.at("STRG"));
        auto tokens = ReadStrings(ReadSection(sections, "TRAN"));
        auto imports = ReferenceTree::Read(ReadSection(sections, "IMPR"), tokens);
        result.classes.insert(classes.begin(), classes.end());
        if (result.classes.size() != classes.size()) {
            throw std::runtime_error("Duplicate NDF classes");
        }
        ByteReader properties(sections.at("PROP"));
        std::vector<LayerDelta::Property> propertyKeys;
        while (properties.Remaining()) {
            auto name = properties.Text();
            auto key = LayerDelta::Property{classes.at(properties.Word()), std::move(name)};
            if (!result.properties.insert(key).second) {
                throw std::runtime_error("Duplicate NDF property declaration");
            }
            propertyKeys.push_back(std::move(key));
        }
        const auto objectCount = visit(sections.at("OBJE"), classes, propertyKeys, strings, imports, result);
        for (auto &[slot, name] : ReferenceTree::Read(ReadSection(sections, "EXPR"), tokens)) {
            const auto identity = ObjectIdentity::Vanilla(slot);
            if (slot >= objectCount || !result.exports.emplace(std::move(name), identity).second) {
                throw std::runtime_error("Invalid NDF export");
            }
        }
        ByteReader topology(ReadSection(sections, "TOPO"));
        while (topology.Remaining()) {
            const auto root = topology.Word();
            const auto identity = ObjectIdentity::Vanilla(root);
            if (root >= objectCount) {
                throw std::runtime_error("Invalid NDF topology root");
            }
            if (result.topology.contains(identity)) {
                result.originalTopologyUnique = false;
            }
            result.topology.insert(identity);
            ++result.originalRootCount;
        }
        result.originalClasses = std::move(classes);
        result.originalProperties = std::move(propertyKeys);
        result.originalTokens = std::move(tokens);
        result.originalImports = std::move(imports);
        const auto chunk = ReadSection(sections, "CHNK");
        result.originalChunk.assign(chunk.begin(), chunk.end());
        return result;
    }

private:
    using Sections = std::map<std::string, std::span<const std::uint8_t>>;

    static Sections ReadSections(std::span<const std::uint8_t> bytes, std::size_t table, NativeTemplate &native) {
        ByteReader toc(bytes.subspan(table));
        if (toc.Text(4) != "TOC0") {
            throw std::runtime_error("Invalid NDF section table");
        }
        const auto count = toc.Count(24);
        Sections sections;
        std::map<std::size_t, std::size_t> occupied;
        for (std::size_t index = 0; index < count; ++index) {
            const auto tag = toc.Text(4);
            toc.Read(4);
            const auto start = toc.LargeWord();
            const auto size = toc.LargeWord();
            if (!std::all_of(tag.begin(), tag.end(),
                             [](char character) {
                                 return (character >= '0' && character <= '9') ||
                                        (character >= 'a' && character <= 'z') ||
                                        (character >= 'A' && character <= 'Z');
                             }) ||
                start < 40 || start > table || size > table - start ||
                !sections.emplace(tag, bytes.subspan(static_cast<std::size_t>(start), static_cast<std::size_t>(size)))
                     .second) {
                throw std::runtime_error("Invalid NDF section");
            }
            if (size) {
                auto next = occupied.lower_bound(static_cast<std::size_t>(start));
                if ((next != occupied.end() && start + size > next->first) ||
                    (next != occupied.begin() && std::prev(next)->second > start)) {
                    throw std::runtime_error("NDF sections overlap");
                }
                occupied.emplace(static_cast<std::size_t>(start), static_cast<std::size_t>(start + size));
            }
            native.sectionOrder.push_back(tag);
            if (tag == "CHNK") {
                auto section = sections.at(tag);
                auto &output = native.opaqueSections[tag];
                output.assign(section.begin(), section.end());
                ByteWriter::SetWord(output, 4, 0);
            } else if (tag != "OBJE" && tag != "CLAS" && tag != "PROP" && tag != "STRG" && tag != "TRAN" &&
                       tag != "IMPR" && tag != "EXPR" && tag != "TOPO") {
                if (size != 0) {
                    throw std::runtime_error("Unsupported nonempty NDF section");
                }
                native.opaqueSections.try_emplace(tag);
            }
        }
        return sections;
    }

    static std::span<const std::uint8_t> ReadSection(const Sections &sections, const char *tag) {
        auto found = sections.find(tag);
        return found == sections.end() ? std::span<const std::uint8_t>{} : found->second;
    }

    static std::vector<std::string> ReadStrings(std::span<const std::uint8_t> bytes) {
        ByteReader reader(bytes);
        std::vector<std::string> result;
        while (reader.Remaining()) {
            result.push_back(reader.Text());
        }
        return result;
    }

    static void ReadObjects(std::span<const std::uint8_t> bytes, const std::vector<std::string> &classes,
                            const std::vector<LayerDelta::Property> &properties,
                            const std::vector<std::string> &strings,
                            const std::map<std::uint32_t, PortableValue::Name> &imports, Document &result) {
        ByteReader reader(bytes);
        std::vector<std::pair<std::uint32_t, std::uint32_t>> references;
        while (reader.Remaining()) {
            auto identity = ObjectIdentity::Vanilla(ByteWriter::Size(result.objects.size()));
            auto &object = result.objects[identity];
            object.className = classes.at(reader.Word());
            for (auto property = reader.Word(); property != 0xabababab; property = reader.Word()) {
                PortableValue value;
                value.type = reader.Word();
                auto start = reader.Position();
                std::vector<NativeValueLayout::Site> sites;
                NativeValueLayout::Visit(reader, value.type, [&](auto site) { sites.push_back(site); });
                auto raw = bytes.subspan(start, reader.Position() - start);
                value.bytes.assign(raw.begin(), raw.end());
                for (auto site : sites) {
                    auto offset = site.offset - start;
                    ByteReader slot(raw.subspan(offset));
                    auto index = slot.Word();
                    PortableValue::Target target;
                    if (site.kind == NativeValueLayout::ReferenceKind::STRING) {
                        target = strings.at(index);
                    } else if (index == UINT32_MAX) {
                        continue;
                    } else if (site.kind == NativeValueLayout::ReferenceKind::OBJECT) {
                        references.emplace_back(index, slot.Word());
                        target = ObjectIdentity::Vanilla(index);
                    } else {
                        target = imports.at(index);
                    }
                    std::fill_n(value.bytes.begin() + offset, site.width, 0);
                    value.relocations.push_back({ByteWriter::Size(offset), std::move(target)});
                }
                if (!object.properties.emplace(properties.at(property), std::move(value)).second) {
                    throw std::runtime_error("Duplicate property in an NDF object");
                }
            }
        }
        for (const auto &[index, declaredClass] : references) {
            auto target = result.objects.find(ObjectIdentity::Vanilla(index));
            if (target == result.objects.end() || classes.at(declaredClass) != target->second.className) {
                throw std::runtime_error("NDF object reference class or index is invalid");
            }
        }
    }
};

}
