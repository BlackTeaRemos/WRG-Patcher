#pragma once

#include "DocumentReader.h"
#include "LayerDeltaReader.h"
#include "SnapshotBinding.h"
#include "../model/SnapshotValue.h"

namespace wrg::ndf::composition {

class DocumentSnapshot final {
public:
    static void Derive(LayerDelta &layer, const Document *parent, SnapshotBinding::Bytes payload,
                       SnapshotBinding::Bytes provenance) {
        SnapshotBinding::Verify(layer, payload, provenance);
        auto edited = DocumentReader::Read(payload);
        __Identify(edited, provenance.subspan(32));
        const Document empty;
        if (!parent) {
            layer.creation = edited.native;
            parent = &empty;
        } else if (parent->native.header != edited.native.header ||
                   parent->native.opaqueSections != edited.native.opaqueSections) {
            throw std::runtime_error("Unsupported NDF header or opaque section change");
        }
        for (const auto &name : edited.classes) {
            if (!parent->classes.contains(name)) {
                layer.classes.insert(name);
            }
        }
        for (const auto &property : edited.properties) {
            if (!parent->properties.contains(property)) {
                layer.properties.insert(property);
            }
        }
        for (const auto &[identity, object] : edited.objects) {
            __Object(layer, *parent, identity, object);
        }
        for (const auto &entry : parent->objects) {
            if (!edited.objects.contains(entry.first)) {
                layer.objects[entry.first].deleted = true;
            }
        }
        for (const auto &[name, identity] : edited.exports) {
            const auto original = parent->exports.find(name);
            if (original == parent->exports.end() || original->second != identity) {
                layer.exports.emplace(name, identity);
            }
        }
        for (const auto &entry : parent->exports) {
            if (!edited.exports.contains(entry.first)) {
                layer.exports.emplace(entry.first, std::nullopt);
            }
        }
        for (const auto &identity : edited.topology) {
            if (!parent->topology.contains(identity)) {
                layer.topology.emplace(identity, true);
            }
        }
        for (const auto &identity : parent->topology) {
            if (!edited.topology.contains(identity)) {
                layer.topology.emplace(identity, false);
            }
        }
    }

private:
    static void __Identify(Document &document, SnapshotBinding::Bytes bytes) {
        ByteReader reader(bytes);
        if (reader.Text(8) != std::string("WGRDNID\0", 8) || reader.Word() != 1 ||
            reader.Count(5) != document.objects.size()) {
            throw std::runtime_error("Invalid full document identity map");
        }
        std::map<ObjectIdentity, ObjectIdentity> names;
        for (const auto &entry : document.objects) {
            names.emplace(entry.first, LayerDeltaReader::ReadIdentity(reader));
        }
        if (reader.Word() != 0) {
            throw std::runtime_error("Full document contains deletion records");
        }
        reader.Finish();
        StageIdentity::Rekey(document, names);
    }

    static void __Object(LayerDelta &layer, const Document &parent, const ObjectIdentity &identity,
                         const Document::Object &object) {
        auto found = parent.objects.find(identity);
        if (found == parent.objects.end() && identity.kind == ObjectIdentity::Kind::FORK) {
            found = parent.objects.find(ObjectIdentity::Vanilla(identity.origin));
        }
        const auto *original = found == parent.objects.end() ? nullptr : &found->second;
        if (!original && (identity.kind != ObjectIdentity::Kind::ADDED || identity.owner != layer.modId)) {
            throw std::runtime_error("New object has no valid owner or fork origin");
        }
        if (original && original->className != object.className) {
            throw std::runtime_error("Existing NDF object changed class");
        }
        LayerDelta::ObjectChange change;
        change.className = object.className;
        for (const auto &[key, value] : object.properties) {
            const auto *before = original && original->properties.contains(key)
                ? &original->properties.at(key) : nullptr;
            auto difference = SnapshotValue::Compare(before, &value);
            if (difference) {
                change.properties.emplace(key, std::move(*difference));
            }
        }
        if (original) {
            for (const auto &entry : original->properties) {
                if (!object.properties.contains(entry.first)) {
                    change.properties.emplace(entry.first, ValueChange{});
                }
            }
        }
        if (!parent.objects.contains(identity) || !change.properties.empty()) {
            layer.objects.emplace(identity, std::move(change));
        }
    }
};

}
