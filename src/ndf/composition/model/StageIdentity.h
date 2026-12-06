#pragma once

#include "Document.h"
#include "../wire/ByteWriter.h"
#include "../../../extensions/trust/Sha256.h"

namespace wrg::ndf::composition {

class StageIdentity final {
public:
    static void Encode(ByteWriter &writer, const ObjectIdentity &identity) {
        if (identity.kind == ObjectIdentity::Kind::VANILLA) {
            writer.Byte(0);
            writer.Word(identity.origin);
        } else if (identity.kind == ObjectIdentity::Kind::ADDED) {
            writer.Byte(1);
            writer.Text(identity.owner);
            writer.Text(identity.local);
        } else if (identity.kind == ObjectIdentity::Kind::FORK) {
            writer.Byte(2);
            writer.Text(identity.owner);
            writer.Word(identity.origin);
        } else {
            throw std::runtime_error("Physical NDF identity escaped its source provenance");
        }
    }

    static std::string Hex(const LayerDelta::Digest &digest) {
        auto text = Sha256::Hex(digest);
        std::transform(text.begin(), text.end(), text.begin(), [](char value) {
            return value >= 'A' && value <= 'F' ? static_cast<char>(value - 'A' + 'a') : value;
        });
        return text;
    }

    static ObjectIdentity Derived(const std::string &owner, const char *kind, const ObjectIdentity &authored,
                                  const ObjectIdentity &seed) {
        if (owner.empty()) {
            throw std::runtime_error("Derived NDF instance has no contributor identity");
        }
        ByteWriter writer;
        writer.Text("wgrd-source-instance-v1");
        writer.Text(kind);
        Encode(writer, authored);
        Encode(writer, seed);
        return {ObjectIdentity::Kind::ADDED, owner,
                std::string(kind) + ":" + Hex(Sha256::Digest(std::move(writer).Finish())), 0};
    }

    static void Source(Document &document, const std::string &owner, const LayerDelta::Digest &digest) {
        if (owner.empty()) {
            return;
        }
        std::map<ObjectIdentity, ObjectIdentity> names;
        const auto prefix = "baseline:" + Hex(digest) + ":";
        for (const auto &[identity, object] : document.objects) {
            if (identity.kind != ObjectIdentity::Kind::VANILLA) {
                throw std::runtime_error("Source provenance requires an untouched parsed document");
            }
            auto ordinal = std::to_string(identity.origin);
            ordinal.insert(0, 10 - ordinal.size(), '0');
            names.emplace(identity, ObjectIdentity{ObjectIdentity::Kind::ADDED, owner, prefix + ordinal, 0});
        }
        Rekey(document, names);
    }

    static void Internalize(Document &document) {
        if (document.explicitProvenance) {
            throw std::runtime_error("NDF stage already contains physical provenance");
        }
        document.explicitProvenance = true;
        std::map<ObjectIdentity, ObjectIdentity> names;
        for (const auto &[identity, object] : document.objects) {
            const auto physical = ObjectIdentity::Baseline(ByteWriter::Size(names.size()));
            names.emplace(identity, physical);
            document.provenance.emplace(physical, identity);
        }
        Rekey(document, names);
    }

    static void Publish(Document &document) {
        if (!document.explicitProvenance) {
            return;
        }
        Rekey(document, document.provenance);
        document.provenance.clear();
        document.explicitProvenance = false;
    }

    static std::vector<std::uint8_t> Sidecar(const Document &document) {
        ByteWriter writer;
        writer.RawText(std::string_view("WGRDNID\0", 8));
        writer.Word(1);
        writer.Word(ByteWriter::Size(document.objects.size()));
        for (const auto &[identity, object] : document.objects) {
            Encode(writer, identity);
        }
        writer.Word(0);
        return std::move(writer).Finish();
    }

    static const LayerDelta::Digest &EmptyMapDigest() {
        static const auto digest = Sha256::Digest(Sidecar(Document{}));
        return digest;
    }

private:
    static void Rekey(Document &document, const std::map<ObjectIdentity, ObjectIdentity> &names) {
        auto resolve = [&](const ObjectIdentity &identity) {
            const auto found = names.find(identity);
            if (found == names.end()) {
                throw std::runtime_error("NDF source identity map has an unresolved reference");
            }
            return found->second;
        };
        std::map<ObjectIdentity, Document::Object> objects;
        for (auto &[identity, object] : document.objects) {
            object.properties.EditValues([&](PortableValue &value) {
                for (auto &relocation : value.relocations) {
                    if (auto *target = std::get_if<ObjectIdentity>(&relocation.target)) {
                        *target = resolve(*target);
                    }
                }
            });
            if (!objects.emplace(resolve(identity), std::move(object)).second) {
                throw std::runtime_error("Distinct NDF instances claimed the same semantic identity");
            }
        }
        for (auto &[name, identity] : document.exports) {
            identity = resolve(identity);
        }
        Topology topology;
        for (const auto &identity : document.topology) {
            topology.insert(resolve(identity));
        }
        document.objects = std::move(objects);
        document.topology = std::move(topology);
    }
};

}
