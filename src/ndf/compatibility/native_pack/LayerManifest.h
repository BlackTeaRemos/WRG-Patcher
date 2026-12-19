#pragma once

#include "LayerPath.h"
#include "OverlayFormat.h"
#include "../../../json/JsonReader.h"
#include "../../../mods/delivery/BaselineDeclaration.h"
#include <map>
#include <optional>
#include <set>
#include <vector>

namespace wrg::ndf {

struct LayerManifest {
    struct Resource {
        std::string family;
        std::string member;
        std::string file;
        std::string binding;
    };

    std::string overlayFile;
    std::optional<wrg::mods::BaselineDeclaration> declaredBaseline;
    std::string modId;
    std::vector<Resource> resources;
    std::vector<std::string> packs;

    static LayerManifest Read(const std::wstring &path) {
        auto text = wrg::mods::MetadataFile::Read(path);
        JsonReader reader(text);
        reader.Expect('{');
        bool first = true;
        std::string field;
        LayerManifest manifest;
        std::optional<wrg::mods::BaselineDeclaration> baseline;
        std::optional<std::vector<Resource>> resources;
        std::optional<std::vector<std::string>> packs;
        while (reader.NextMember(first, field)) {
            if (field == "ndf") {
                if (!manifest.overlayFile.empty() || reader.ReadString() != overlay::FILE_NAME) {
                    throw std::runtime_error("Invalid or duplicate NDAF reference");
                }
                manifest.overlayFile = overlay::FILE_NAME;
            } else if (field == "layer_id") {
                if (!manifest.modId.empty()) {
                    throw std::runtime_error("Duplicate layered identity");
                }
                manifest.modId = reader.ReadString();
                if (manifest.modId.empty() || manifest.modId.size() > 128 ||
                    manifest.modId.find_first_not_of(
                        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_.") != std::string::npos) {
                    throw std::runtime_error("Invalid layered identity");
                }
            } else if (field == "baseline" && reader.ValueKind() != 'n') {
                if (baseline) {
                    throw std::runtime_error("Duplicate dependent baseline declaration");
                }
                baseline = wrg::mods::BaselineDeclaration::Read(reader);
            } else if (field == "resources" && reader.ValueKind() != 'n') {
                if (resources) {
                    throw std::runtime_error("Duplicate resource file manifest");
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
        if (manifest.overlayFile.empty() || manifest.modId.empty() || !packs) {
            throw std::runtime_error("Missing NDAF overlay, layer identity or native pack inventory");
        }
        if (resources && !baseline) {
            throw std::runtime_error("Resource files require a dependent overlay");
        }
        if (resources) {
            manifest.resources = std::move(*resources);
        }
        manifest.declaredBaseline = std::move(baseline);
        manifest.packs = std::move(*packs);
        return manifest;
    }

private:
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
                if (reader.ReadByte() != 2) {
                    throw std::runtime_error("Unsupported resource file manifest format");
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
                        if (key != "pack" && key != "path" && key != "file" && key != "binding") {
                            throw std::runtime_error("Unsupported resource file entry field");
                        }
                        if (!entry.emplace(key, reader.ReadString()).second) {
                            throw std::runtime_error("Duplicate resource file entry field");
                        }
                    }
                    if (entry.size() != 4) {
                        throw std::runtime_error("Incomplete resource file entry");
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
                    resources.push_back({std::move(family), std::move(member), LayerPath::Relative(entry.at("file")),
                                         entry.at("binding")});
                }
            } else {
                throw std::runtime_error("Unsupported resource file contract field");
            }
        }
        if (fields.size() != 2 || !fields.contains("format") || !fields.contains("entries")) {
            throw std::runtime_error("Incomplete resource file contract");
        }
        return resources;
    }
};

}
