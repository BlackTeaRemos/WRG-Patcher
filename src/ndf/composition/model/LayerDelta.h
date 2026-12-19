#pragma once

#include "NativeTemplate.h"
#include "ValueChange.h"

#include <array>
#include <optional>
#include <set>

namespace wrg::ndf::composition {

struct LayerDelta {
public:
    LayerDelta() = default;
    LayerDelta(const LayerDelta &) = delete;
    LayerDelta &operator=(const LayerDelta &) = delete;
    LayerDelta(LayerDelta &&) = default;
    LayerDelta &operator=(LayerDelta &&) = default;

    using Digest = std::array<std::uint8_t, 32>;
    using Property = std::pair<std::string, std::string>;

    struct ObjectChange {
    public:
        ObjectChange() = default;
        ObjectChange(const ObjectChange &) = delete;
        ObjectChange &operator=(const ObjectChange &) = delete;
        ObjectChange(ObjectChange &&) = default;
        ObjectChange &operator=(ObjectChange &&) = default;

        bool deleted = false;
        std::string className;
        std::map<Property, ValueChange> properties;
    };

    std::uint32_t format = 1;
    std::optional<Digest> declaredBaseline;
    std::optional<Digest> admittedBaseline;
    std::optional<Digest> admittedIdentity;
    std::string path;
    std::string modId;
    std::optional<Digest> baseline;
    std::optional<NativeTemplate> creation;
    std::set<std::string> classes;
    std::set<Property> properties;
    std::map<ObjectIdentity, ObjectChange> objects;
    std::map<PortableValue::Name, std::optional<ObjectIdentity>> exports;
    std::map<ObjectIdentity, bool> topology;
};

}
