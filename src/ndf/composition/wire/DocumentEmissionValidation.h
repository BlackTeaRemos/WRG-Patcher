#pragma once

#include "DocumentReader.h"
#include "NullImportCanonicalizer.h"
#include <algorithm>

namespace wrg::ndf::composition {

class DocumentEmissionValidation final {
public:
    static void Check(const Document &expected, std::span<const std::uint8_t> bytes) {
        if (bytes.size() < 48) {
            Fail("header extent");
        }
        const auto table = ByteReader(bytes.subspan(16)).Word();
        const auto length = ByteReader(bytes.subspan(32)).Word();
        if (length != bytes.size() || table < 40 || table > bytes.size() - 8) {
            Fail("header extent");
        }
        ByteReader directory(bytes.subspan(table));
        if (directory.Text(4) != "TOC0") {
            Fail("section directory");
        }
        const auto sections = directory.Word();
        if (8ull + 24ull * sections != bytes.size() - table) {
            Fail("section directory extent");
        }

        const auto actual = DocumentReader::Read(bytes);
        auto header = expected.native.header;
        ByteWriter::SetWord(header, 12, 0);
        ByteWriter::SetWord(header, 16, 0);
        ByteWriter::SetWord(header, 32, 0);
        if (actual.native.header != header || actual.native.opaqueSections != expected.native.opaqueSections ||
            actual.originalClasses != expected.ClassOrder() || actual.originalProperties != expected.PropertyOrder() ||
            actual.objects.size() != expected.objects.size()) {
            Fail("native metadata or graph cardinality");
        }
        const auto &order = actual.native.sectionOrder;
        const auto &original = expected.native.sectionOrder;
        if (order.size() < original.size() || !std::equal(original.begin(), original.end(), order.begin())) {
            Fail("section order");
        }
        for (std::size_t index = original.size(); index < order.size(); ++index) {
            const auto &tag = order[index];
            if (tag != "TRAN" && tag != "IMPR" && tag != "EXPR" && tag != "TOPO") {
                Fail("unexpected section");
            }
        }
        if (!actual.originalChunk.empty() &&
            (actual.originalChunk.size() < 8 ||
             ByteReader(std::span(actual.originalChunk).subspan(4)).Word() != expected.objects.size())) {
            Fail("chunk object count");
        }

        std::map<ObjectIdentity, ObjectIdentity> identities;
        for (const auto &[identity, object] : expected.objects) {
            identities.emplace(identity, ObjectIdentity::Vanilla(ByteWriter::Size(identities.size())));
        }
        for (const auto &[identity, object] : expected.objects) {
            const auto &read = actual.objects.at(identities.at(identity));
            if (read.className != object.className || read.properties.size() != object.properties.size()) {
                Fail("object class or property cardinality");
            }
            if (!std::equal(object.properties.WireOrder().begin(), object.properties.WireOrder().end(),
                            read.properties.WireOrder().begin(), read.properties.WireOrder().end(),
                            [](const auto *a, const auto *b) { return a->first == b->first; })) {
                Fail("object property order");
            }
            for (const auto &[key, value] : object.properties) {
                const auto found = read.properties.find(key);
                if (found == read.properties.end()) {
                    Fail("missing property");
                }
                auto canonical = NullImportCanonicalizer::Canonicalize(value);
                auto normalized = canonical ? std::move(*canonical) : value;
                for (auto &relocation : normalized.relocations) {
                    std::size_t width = 4;
                    if (auto *target = std::get_if<ObjectIdentity>(&relocation.target)) {
                        *target = identities.at(*target);
                        width = 8;
                    }
                    if (relocation.offset > normalized.bytes.size() ||
                        width > normalized.bytes.size() - relocation.offset) {
                        Fail("relocation extent");
                    }
                    std::fill_n(normalized.bytes.begin() + relocation.offset, width, 0);
                }
                std::sort(normalized.relocations.begin(), normalized.relocations.end(),
                          [](const auto &left, const auto &right) { return left.offset < right.offset; });
                if (normalized != found->second) {
                    Fail("property payload or reference identity");
                }
            }
        }
        std::map<PortableValue::Name, ObjectIdentity> exports;
        for (const auto &[name, identity] : expected.exports) {
            exports.emplace(name, identities.at(identity));
        }
        if (actual.exports != exports || actual.originalRootCount != expected.topology.size() ||
            !std::equal(expected.topology.begin(), expected.topology.end(), actual.topology.begin(),
                        actual.topology.end(),
                        [&](const auto &root, const auto &emitted) { return identities.at(root) == emitted; })) {
            Fail("exports or topology order");
        }
    }

private:
    [[noreturn]] static void Fail(const char *part) {
        throw std::runtime_error(std::string("Composed NDF readback differs: ") + part);
    }
};

}
