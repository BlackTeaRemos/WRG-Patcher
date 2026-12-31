#pragma once

#include "DocumentReader.h"
#include <array>
#include <cstdint>
#include <map>
#include <span>
#include <vector>

namespace wrg::ndf::composition {

class SnapshotIndex final {
public:
    using Bytes = std::span<const std::uint8_t>;
    using Guid = std::array<std::uint8_t, 16>;
    using Descriptors = std::map<Guid, std::vector<std::uint32_t>>;

    explicit SnapshotIndex(Bytes bytes) {
        _schema = DocumentReader::ReadIndexed(bytes,
            [this](Bytes objects, const auto &classes, const auto &properties, const auto &strings,
                   const auto &imports, Document &) {
                __Index(objects, classes.size(), properties, strings.size(), imports);
                __References(objects);
                return _classes.size();
            });
    }

    std::size_t Count() const noexcept {
        return _classes.size();
    }

    const std::string &ClassAt(std::uint32_t slot) const {
        return _schema.originalClasses.at(_classes.at(slot));
    }

    const Descriptors &DescriptorIds() const noexcept {
        return _descriptors;
    }

    bool CanPublish(const SnapshotIndex &parent, Bytes bytes) const {
        if (_schema.native.header != parent._schema.native.header ||
            _schema.native.opaqueSections != parent._schema.native.opaqueSections) {
            throw std::runtime_error("Unsupported NDF header or opaque section change");
        }
        const auto table = ByteReader(bytes.subspan(16)).Word();
        const auto length = ByteReader(bytes.subspan(32)).Word();
        if (length != bytes.size() || table > bytes.size() - 8 ||
            8ull + 24ull * _schema.native.sectionOrder.size() != bytes.size() - table) {
            throw std::runtime_error("Invalid native snapshot extent");
        }
        const auto &chunk = _schema.originalChunk;
        if (chunk.size() != 8 || ByteReader(std::span(chunk).subspan(4)).Word() != Count()) {
            return false;
        }
        if (!_schema.originalTopologyUnique || _nullImport) {
            return false;
        }
        const auto &order = _schema.native.sectionOrder;
        const auto &original = parent._schema.native.sectionOrder;
        if (order.size() < original.size() || !std::equal(original.begin(), original.end(), order.begin())) {
            return false;
        }
        for (auto index = original.size(); index < order.size(); ++index) {
            const auto &tag = order[index];
            if (tag != "TRAN" && tag != "IMPR" && tag != "EXPR" && tag != "TOPO") {
                return false;
            }
        }
        return true;
    }

private:
    Document _schema;
    std::vector<std::uint32_t> _classes;
    Descriptors _descriptors;
    bool _nullImport = false;

    void __Index(Bytes objects, std::size_t classes, const std::vector<LayerDelta::Property> &properties,
                 std::size_t strings, const std::map<std::uint32_t, PortableValue::Name> &imports) {
        ByteReader reader(objects);
        std::vector<std::uint32_t> visited(properties.size(), UINT32_MAX);
        while (reader.Remaining()) {
            const auto slot = ByteWriter::Size(_classes.size());
            const auto classId = reader.Word();
            if (classId >= classes) {
                throw std::runtime_error("Unknown NDF snapshot class");
            }
            _classes.push_back(classId);
            for (auto property = reader.Word(); property != 0xabababab; property = reader.Word()) {
                if (property >= properties.size() || visited[property] == slot) {
                    throw std::runtime_error("Unknown or duplicate NDF snapshot property");
                }
                visited[property] = slot;
                const auto type = reader.Word();
                if (type == 0x1a && properties[property].second == "DescriptorId") {
                    Guid id{};
                    const auto data = reader.Read(id.size());
                    std::copy(data.begin(), data.end(), id.begin());
                    auto &owners = _descriptors[id];
                    if (owners.empty() || owners.back() != slot) {
                        owners.push_back(slot);
                    }
                    continue;
                }
                NativeValueLayout::Visit(reader, type, [&](const NativeValueLayout::Site &site) {
                    if (site.kind == NativeValueLayout::ReferenceKind::OBJECT) {
                        return;
                    }
                    const auto index = ByteReader(objects.subspan(site.offset)).Word();
                    if (site.kind == NativeValueLayout::ReferenceKind::STRING) {
                        if (index >= strings) {
                            throw std::runtime_error("Unknown NDF snapshot string");
                        }
                    } else if (index == UINT32_MAX) {
                        _nullImport = true;
                    } else if (!imports.contains(index)) {
                        throw std::runtime_error("Unknown NDF snapshot import");
                    }
                });
            }
        }
    }

    void __References(Bytes objects) const {
        ByteReader reader(objects);
        while (reader.Remaining()) {
            reader.Word();
            while (reader.Word() != 0xabababab) {
                const auto type = reader.Word();
                NativeValueLayout::Visit(reader, type, [&](const NativeValueLayout::Site &site) {
                    if (site.kind != NativeValueLayout::ReferenceKind::OBJECT) {
                        return;
                    }
                    ByteReader reference(objects.subspan(site.offset));
                    const auto index = reference.Word();
                    if (index != UINT32_MAX && (index >= _classes.size() || _classes[index] != reference.Word())) {
                        throw std::runtime_error("Invalid NDF snapshot object reference or class");
                    }
                });
            }
        }
    }
};

}
