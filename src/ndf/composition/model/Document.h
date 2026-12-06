#pragma once

#include "PropertyValues.h"
#include "Topology.h"

namespace wrg::ndf::composition {

struct Document {
    struct Object {
        std::string className;
        PropertyValues properties;
    };

    std::map<ObjectIdentity, ObjectIdentity> provenance;
    bool explicitProvenance = false;
    NativeTemplate native;
    std::vector<std::string> originalClasses;
    std::vector<LayerDelta::Property> originalProperties;
    std::vector<std::string> originalTokens;
    std::vector<std::uint8_t> originalChunk;
    std::map<std::uint32_t, PortableValue::Name> originalImports;
    std::size_t originalRootCount = 0;
    bool originalTopologyCanonical = true;
    std::set<std::string> classes;
    std::set<LayerDelta::Property> properties;
    std::map<ObjectIdentity, Object> objects;
    std::map<PortableValue::Name, ObjectIdentity> exports;
    Topology topology;

    std::vector<std::string> ClassOrder() const { return DeclarationOrder(classes, originalClasses); }
    std::vector<LayerDelta::Property> PropertyOrder() const { return DeclarationOrder(properties, originalProperties); }

private:
    template <typename Item>
    static std::vector<Item> DeclarationOrder(const std::set<Item> &members, const std::vector<Item> &original) {
        auto additions = members;
        std::vector<Item> result;
        result.reserve(members.size());
        for (const auto &item : original) {
            if (additions.erase(item)) {
                result.push_back(item);
            }
        }
        result.insert(result.end(), additions.begin(), additions.end());
        return result;
    }
};

}
