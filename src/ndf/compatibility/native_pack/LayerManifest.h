#pragma once

#include "LayerPath.h"
#include "../../../json/JsonReader.h"
#include "../../../mods/delivery/BaselineDeclaration.h"
#include <map>
#include <optional>
#include <set>
#include <vector>

namespace wrg::ndf {

struct LayerManifest {
    struct Document {
        std::string family;
        std::string member;
        std::string carrier;
        std::string delta;
    };

    struct Resource {
        std::string family;
        std::string member;
        std::string delta;
    };

    unsigned int format = 1;
    std::optional<wrg::mods::BaselineDeclaration> declaredBaseline;
    std::string modId;
    std::string baseline;
    std::vector<Document> documents;
    std::vector<Resource> resources;
    std::vector<std::string> packs;

    static LayerManifest Read(const std::wstring &path) {
        auto text = wrg::mods::MetadataFile::Read(path);
        JsonReader reader(text);
        reader.Expect('{');
        bool first = true;
        std::string field;
        std::optional<LayerManifest> manifest;
        std::optional<wrg::mods::BaselineDeclaration> baseline;
        std::optional<std::vector<Resource>> resources;
        std::optional<std::vector<std::string>> packs;
        while (reader.NextMember(first, field)) {
            if (field == "ndf") {
                if (manifest) {
                    throw std::runtime_error("Duplicate layered NDF manifest");
                }
                manifest = __ReadNdf(reader);
            } else if (field == "baseline" && reader.ValueKind() != 'n') {
                if (baseline) {
                    throw std::runtime_error("Duplicate dependent baseline declaration");
                }
                baseline = wrg::mods::BaselineDeclaration::Read(reader);
            } else if (field == "resources" && reader.ValueKind() != 'n') {
                if (resources) {
                    throw std::runtime_error("Duplicate resource delta manifest");
                }
                resources = __ReadResources(reader);
            } else if (field == "packs") {
                if (packs) {
                    throw std::runtime_error("Duplicate layered pack inventory");
                }
                packs.emplace();
                std::set<std::string> seen;
                reader.Expect('[');
                bool firstPack = true;
                while (reader.NextElement(firstPack)) {
                    auto path = LayerPath::Relative(reader.ReadString());
                    if (!seen.insert(LayerPath::Lower(path)).second) {
                        throw std::runtime_error("Duplicate layered native pack path: " + path);
                    }
                    packs->push_back(std::move(path));
                }
            } else {
                reader.SkipValue();
            }
        }
        reader.Finish();
        if (!manifest || !packs) {
            throw std::runtime_error("Layered mod has no NDF manifest or native pack inventory");
        }
        if ((manifest->format == 2) != baseline.has_value()) {
            throw std::runtime_error("Dependent NDF manifest requires its exact baseline contract");
        }
        if (resources && manifest->format != 2) {
            throw std::runtime_error("Resource deltas require a dependent format-2 manifest");
        }
        manifest->resources = resources ? std::move(*resources) : std::vector<Resource>{};
        manifest->declaredBaseline = std::move(baseline);
        manifest->packs = std::move(*packs);
        return std::move(*manifest);
    }

private:
    static LayerManifest __ReadNdf(JsonReader &reader) {
        LayerManifest manifest;
        reader.Expect('{');
        bool first = true;
        std::string field;
        std::set<std::string> fields;
        while (reader.NextMember(first, field)) {
            if (!fields.insert(field).second) {
                throw std::runtime_error("Duplicate layered NDF manifest field");
            }
            if (field == "format") {
                manifest.format = reader.ReadByte();
                if (manifest.format != 1 && manifest.format != 2) {
                    throw std::runtime_error("Unsupported layered NDF manifest format");
                }
            } else if (field == "mod_id") {
                manifest.modId = reader.ReadString();
            } else if (field == "baseline_pack") {
                manifest.baseline = LayerPath::Relative(reader.ReadString());
            } else if (field == "documents") {
                reader.Expect('[');
                bool firstDocument = true;
                while (reader.NextElement(firstDocument)) {
                    manifest.documents.push_back(__ReadDocument(reader));
                }
            } else {
                reader.SkipValue();
            }
        }
        if (manifest.modId.empty() || manifest.modId.size() > 128 ||
            !std::all_of(manifest.modId.begin(), manifest.modId.end(),
                         [](char value) {
                             return (value >= 'a' && value <= 'z') || (value >= 'A' && value <= 'Z') ||
                                    (value >= '0' && value <= '9') || value == '-' || value == '_' || value == '.';
                         }) ||
            manifest.baseline.empty() || !fields.contains("format") || !fields.contains("documents")) {
            throw std::runtime_error("Incomplete layered NDF manifest");
        }
        return manifest;
    }

    static std::vector<Resource> __ReadResources(JsonReader &reader) {
        reader.Expect('{');
        bool first = true;
        std::string field;
        std::set<std::string> fields;
        std::vector<Resource> resources;
        while (reader.NextMember(first, field)) {
            if (!fields.insert(field).second) {
                throw std::runtime_error("Duplicate resource contract field");
            }
            if (field == "format") {
                if (reader.ReadByte() != 1) {
                    throw std::runtime_error("Unsupported resource delta manifest format");
                }
            } else if (field == "entries") {
                reader.Expect('[');
                bool firstEntry = true;
                while (reader.NextElement(firstEntry)) {
                    reader.Expect('{');
                    bool firstMember = true;
                    std::string key;
                    std::map<std::string, std::string> entry;
                    while (reader.NextMember(firstMember, key)) {
                        if (key != "pack" && key != "path" && key != "delta") {
                            throw std::runtime_error("Unsupported resource delta entry field");
                        }
                        if (!entry.emplace(key, reader.ReadString()).second) {
                            throw std::runtime_error("Duplicate resource delta entry field");
                        }
                    }
                    if (entry.size() != 3) {
                        throw std::runtime_error("Incomplete resource delta entry");
                    }
                    auto family = LayerPath::Lower(LayerPath::Relative(entry.at("pack")));
                    auto member = LayerPath::Member(entry.at("path"));
                    if (family.ends_with(".spk") &&
                        (family.starts_with("data/wargame/pc/") || family.starts_with("maps/wargame/pc/"))) {
                        if (LayerPath::Lower(LayerPath::Relative(entry.at("path"))) != family) {
                            throw std::runtime_error("Standalone SPK resource path differs from its target");
                        }
                    } else {
                        family = LayerPath::Family(entry.at("pack"));
                    }
                    resources.push_back({std::move(family), std::move(member), LayerPath::Relative(entry.at("delta"))});
                }
            } else {
                throw std::runtime_error("Unsupported resource delta contract field");
            }
        }
        if (fields.size() != 2 || !fields.contains("format") || !fields.contains("entries")) {
            throw std::runtime_error("Incomplete resource delta contract");
        }
        return resources;
    }

    static Document __ReadDocument(JsonReader &reader) {
        reader.Expect('{');
        bool first = true;
        std::map<std::string, std::string> fields;
        std::string field;
        while (reader.NextMember(first, field)) {
            if (field == "pack" || field == "path" || field == "baseline_pack" || field == "delta") {
                if (!fields.emplace(field, reader.ReadString()).second) {
                    throw std::runtime_error("Duplicate layered document field");
                }
            } else {
                reader.SkipValue();
            }
        }
        if (fields.size() != 4) {
            throw std::runtime_error("Incomplete layered document declaration");
        }
        auto carrier = fields.at("baseline_pack");
        if (!carrier.empty()) {
            carrier = LayerPath::Relative(std::move(carrier));
        }
        return {LayerPath::Family(fields.at("pack")), LayerPath::Member(fields.at("path")), std::move(carrier),
                LayerPath::Relative(fields.at("delta"))};
    }
};

}
