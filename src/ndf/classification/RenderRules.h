#pragma once

#include "../composition/model/Document.h"
#include <algorithm>
#include <deque>
#include <set>
#include <string_view>

namespace wrg::ndf::classification {

class RenderRules final {
public:
    using Object = composition::Document::Object;
    using Value = composition::PortableValue;
    using Property = composition::LayerDelta::Property;

    explicit RenderRules(const composition::Document &document) : _document(document) {}

    bool Exclusive(const Object &object) {
        if (!_built) {
            _built = true;
            _valid = Build();
        }
        return _valid && _exclusive.contains(&object);
    }

    static bool Boolean(const Value *value) {
        return !value || (value->type == 0 && value->bytes.size() == 1 &&
                          value->bytes.front() <= 1 && value->relocations.empty());
    }

    static bool MeshPath(const Value &value) {
        const auto *text = String(value, 0x1c);
        constexpr std::string_view PREFIX = "GameData:/Assets/3D/Units/";
        constexpr std::string_view SUFFIX = ".Ase2NdfBin";
        if (!text || text->size() > 4096 || !text->starts_with(PREFIX) || !text->ends_with(SUFFIX) ||
            text->find('\\') != std::string::npos || text->find('\0') != std::string::npos) {
            return false;
        }
        std::string_view tail(*text);
        tail.remove_prefix(PREFIX.size());
        while (true) {
            const auto slash = tail.find('/');
            const auto part = tail.substr(0, slash);
            if (part.empty() || part == "." || part == ".." || part.find(':') != std::string_view::npos) {
                return false;
            }
            if (slash == std::string_view::npos) {
                return part.size() > SUFFIX.size();
            }
            tail.remove_prefix(slash + 1);
        }
    }

    static const Object *Local(const composition::Document &document, const Value &value) {
        if (value.type != 9 || value.bytes.size() != 12 || value.relocations.size() != 1 ||
            Word(value.bytes, 0) != 0xbbbbbbbb || !Zero(value.bytes, 4, 8) ||
            value.relocations.front().offset != 4) {
            return nullptr;
        }
        const auto *identity = std::get_if<composition::ObjectIdentity>(&value.relocations.front().target);
        if (!identity) {
            return nullptr;
        }
        const auto found = document.objects.find(*identity);
        return found == document.objects.end() ? nullptr : &found->second;
    }

    bool LocalList(const Value &value, std::vector<const Object *> &targets) const {
        return References(value, 0x11, targets);
    }

    bool Pylons(const Value &value, std::set<const Object *> &covered, std::size_t &remaining,
                bool beforeOnly = false) {
        if (!remaining || value.relocations.size() > remaining - 1) {
            return false;
        }
        remaining -= 1 + value.relocations.size();
        std::vector<const Object *> pending;
        if (!References(value, 0x11, pending) ||
            !std::all_of(pending.begin(), pending.end(), [](const auto *object) {
                return object->className == "TDepictionTemplate";
            })) {
            return false;
        }
        std::set<const Object *> visited;
        while (!pending.empty()) {
            if (!remaining) {
                return false;
            }
            --remaining;
            const auto *object = pending.back();
            pending.pop_back();
            if (!visited.insert(object).second) {
                continue;
            }
            if (visited.size() > MAXIMUM_CLOSURE ||
                (!Exclusive(*object) && !(beforeOnly && SharedTerminal(*object))) ||
                !PylonObject(*object, pending)) {
                return false;
            }
        }
        covered.insert(visited.begin(), visited.end());
        return true;
    }

private:
    static constexpr std::size_t MAXIMUM_STEPS = 8 * 1024 * 1024;
    static constexpr std::size_t MAXIMUM_CLOSURE = 64 * 1024;

    struct Route {
        std::string_view source;
        std::string_view property;
        std::uint32_t type;
        std::string_view target;
        bool boundary = false;
    };

    struct Edge {
        const Object *source;
        const Object *target;
        bool boundary;
    };

    static std::uint32_t Word(const std::vector<std::uint8_t> &bytes, std::size_t offset) {
        return static_cast<std::uint32_t>(bytes[offset]) |
               (static_cast<std::uint32_t>(bytes[offset + 1]) << 8) |
               (static_cast<std::uint32_t>(bytes[offset + 2]) << 16) |
               (static_cast<std::uint32_t>(bytes[offset + 3]) << 24);
    }

    static bool Zero(const std::vector<std::uint8_t> &bytes, std::size_t offset, std::size_t count) {
        return std::all_of(bytes.begin() + offset, bytes.begin() + offset + count,
                           [](std::uint8_t byte) { return byte == 0; });
    }

    static const std::string *String(const Value &value, std::uint32_t type) {
        if (value.type != type || value.bytes.size() != 4 || !Zero(value.bytes, 0, 4) ||
            value.relocations.size() != 1 || value.relocations.front().offset != 0) {
            return nullptr;
        }
        return std::get_if<std::string>(&value.relocations.front().target);
    }

    static bool SharedTerminal(const Object &object) {
        if (object.className == "TAdditionalMaterialTags") {
            return object.properties.empty();
        }
        if (object.className != "TDepictionDescriptor" || object.properties.size() != 2) {
            return false;
        }
        const auto selector = object.properties.find({object.className, "SelectorId"});
        const auto skeleton = object.properties.find({object.className, "RequireOthersSkeleton"});
        if (selector == object.properties.end() || skeleton == object.properties.end()) {
            return false;
        }
        const auto *name = String(selector->second, 7);
        return name && *name == "none" && Boolean(&skeleton->second) && skeleton->second.bytes.front() == 1;
    }

    static bool Scalar(const Value &value, std::uint32_t type) {
        return value.type == type && value.bytes.size() == 4 && value.relocations.empty() &&
               (type != 5 || (Word(value.bytes, 0) & 0x7f800000) != 0x7f800000);
    }

    static bool Import(const Value &value, const Value::Name &name) {
        if (value.type != 9 || value.bytes.size() != 8 || Word(value.bytes, 0) != 0xaaaaaaaa ||
            !Zero(value.bytes, 4, 4) || value.relocations.size() != 1 ||
            value.relocations.front().offset != 4) {
            return false;
        }
        const auto *target = std::get_if<Value::Name>(&value.relocations.front().target);
        return target && *target == name;
    }

    bool References(const Value &value, std::uint32_t type, std::vector<const Object *> &targets) const {
        if (value.type != type) {
            return false;
        }
        if (type == 9) {
            const auto *target = Local(_document, value);
            if (!target) {
                return false;
            }
            targets.push_back(target);
            return true;
        }
        if (type != 0x11 || value.bytes.size() < 4) {
            return false;
        }
        const auto count = Word(value.bytes, 0);
        if (count > MAXIMUM_CLOSURE || count != value.relocations.size() ||
            count != (value.bytes.size() - 4) / 16 || value.bytes.size() != 4ull + 16ull * count) {
            return false;
        }
        for (std::size_t index = 0; index < count; ++index) {
            const auto offset = 4 + 16 * index;
            const auto &reference = value.relocations[index];
            const auto *identity = std::get_if<composition::ObjectIdentity>(&reference.target);
            if (Word(value.bytes, offset) != 9 || Word(value.bytes, offset + 4) != 0xbbbbbbbb ||
                !Zero(value.bytes, offset + 8, 8) || reference.offset != offset + 8 || !identity) {
                return false;
            }
            const auto object = _document.objects.find(*identity);
            if (object == _document.objects.end()) {
                return false;
            }
            targets.push_back(&object->second);
        }
        return true;
    }

    static const Route *Transit(const Object &object, const Property &key) {
        if (object.className != key.first) {
            return nullptr;
        }
        constexpr static Route ROUTES[]{
            {"TGroupeCombatModuleDescriptor", "GfxWeaponModels", 9, "TWeaponModelHolder", true},
            {"TWeaponModelHolder", "GfxWeaponModel", 9, "TTimelyReceiverFactoryCarrier", true},
            {"TWeaponModelHolder", "GfxSecondaryWeaponModel", 9, "TTimelyReceiverFactoryCarrier", true},
            {"TWeaponModelHolder", "GroupDepiction", 9, "TTimelyReceiverFactoryCarrier", true},
            {"TTimelyReceiverFactoryCarrier", "DepictionTemplate", 9, "TDepictionTemplate"},
            {"TDepictionTemplate", "DepictionAlternatives", 0x11, "TDepictionDescriptor"},
            {"TDepictionTemplate", "SubDepictions", 0x11, "TSubDepiction"},
            {"TDepictionTemplate", "SubDepictionGenerators", 0x11, "TMissileCarriageSubDepictionGenerator", true},
            {"TDepictionTemplate", "Selector", 9, "TDepictionPylonSelector"},
            {"TDepictionDescriptor", "MeshDescriptor", 9, "TResourceMultiMaterialMesh"},
            {"TDepictionDescriptor", "AdditionalMaterialTags", 9, "TAdditionalMaterialTags"},
            {"TSubDepiction", "Depiction", 9, "TDepictionTemplate"},
            {"TMissileCarriageSubDepictionGenerator", "MissileCarriageConnoisseur", 9, "TMissileCarriageConnoisseur"},
            {"TMissileCarriageSubDepictionGenerator", "Pylons", 9, "TMultiPylonSet"},
            {"TMissileCarriageConnoisseur", "MeshDescriptor", 9, "TResourceMultiMaterialMesh", true},
            {"TMissileCarriageConnoisseur", "PylonSet", 9, "TMultiPylonSet", true},
            {"TMultiPylonSet", "DefaultPylonSet", 9, "TDepictionPylonSet"},
            {"TMultiPylonSet", "BombPylonSet", 9, "TDepictionPylonSet"},
            {"TMultiPylonSet", "PodPylonSet", 9, "TDepictionPylonSet"},
            {"TDepictionPylonSet", "Pylons", 0x11, "TDepictionTemplate"}};
        const auto found = std::find_if(std::begin(ROUTES), std::end(ROUTES), [&](const Route &route) {
            return route.source == object.className && route.property == key.second;
        });
        return found == std::end(ROUTES) ? nullptr : found;
    }

    bool Build() {
        std::vector<Edge> edges;
        std::map<const Object *, std::vector<const Object *>> outgoing, dependent;
        std::set<const Object *> contaminated;
        std::deque<const Object *> pending;
        std::size_t remaining = MAXIMUM_STEPS;
        for (const auto &[identity, object] : _document.objects) {
            if (!remaining) {
                return false;
            }
            --remaining;
            for (const auto &[key, value] : object.properties) {
                if (!remaining || value.relocations.size() > remaining - 1) {
                    return false;
                }
                remaining -= 1 + value.relocations.size();
                if (key.second == "DescriptorId") {
                    contaminated.insert(&object);
                }
                const auto *route = Transit(object, key);
                std::vector<const Object *> targets;
                const bool admitted = route && References(value, route->type, targets) &&
                    std::all_of(targets.begin(), targets.end(), [&](const auto *target) {
                        return target->className == route->target;
                    });
                if (admitted) {
                    for (const auto *target : targets) {
                        edges.push_back({&object, target, route->boundary});
                        outgoing[&object].push_back(target);
                        if (route->boundary) {
                            pending.push_back(target);
                        } else {
                            dependent[&object].push_back(target);
                        }
                    }
                } else {
                    for (const auto &relocation : value.relocations) {
                        if (const auto *target = std::get_if<composition::ObjectIdentity>(&relocation.target)) {
                            const auto found = _document.objects.find(*target);
                            if (found == _document.objects.end()) {
                                return false;
                            }
                            contaminated.insert(&found->second);
                        }
                    }
                }
            }
        }
        for (const auto &[name, identity] : _document.exports) {
            const auto found = _document.objects.find(identity);
            if (found == _document.objects.end()) {
                return false;
            }
            contaminated.insert(&found->second);
        }
        while (!pending.empty()) {
            const auto *object = pending.front();
            pending.pop_front();
            if (!_exclusive.insert(object).second) {
                continue;
            }
            const auto found = outgoing.find(object);
            if (found != outgoing.end()) {
                pending.insert(pending.end(), found->second.begin(), found->second.end());
            }
        }
        for (const auto &edge : edges) {
            if (!edge.boundary && !_exclusive.contains(edge.source)) {
                contaminated.insert(edge.target);
            }
        }
        pending.assign(contaminated.begin(), contaminated.end());
        while (!pending.empty()) {
            const auto *object = pending.front();
            pending.pop_front();
            _exclusive.erase(object);
            const auto found = dependent.find(object);
            if (found != dependent.end()) {
                for (const auto *target : found->second) {
                    if (contaminated.insert(target).second) {
                        pending.push_back(target);
                    }
                }
            }
        }
        return true;
    }

    bool PylonObject(const Object &object, std::vector<const Object *> &pending) const {
        if (object.className == "TAdditionalMaterialTags") {
            return object.properties.empty();
        }
        std::set<std::string_view> names;
        for (const auto &[key, value] : object.properties) {
            if (key.first != object.className || !names.insert(key.second).second) {
                return false;
            }
            if (object.className == "TDepictionTemplate") {
                if (key.second != "DepictionAlternatives" && key.second != "Selector") {
                    return false;
                }
            } else if (object.className == "TDepictionDescriptor") {
                if (key.second == "SelectorId") {
                    if (!String(value, 7)) {
                        return false;
                    }
                    continue;
                }
                if (key.second == "RequireOthersSkeleton") {
                    if (!Boolean(&value)) {
                        return false;
                    }
                    continue;
                }
                if (key.second != "MeshDescriptor" && key.second != "AdditionalMaterialTags") {
                    return false;
                }
            } else if (object.className == "TResourceMultiMaterialMesh") {
                if (key.second == "FileName" ? !MeshPath(value) :
                    key.second == "UsefulnessMask" ? !Scalar(value, 3) : true) {
                    return false;
                }
                continue;
            } else if (object.className == "TDepictionPylonSelector") {
                if (key.second == "HighLimit" || key.second == "HighLimitFar") {
                    if (!Scalar(value, 5)) {
                        return false;
                    }
                } else if (key.second == "Camera") {
                    if (!Import(value, {"$", "M3D", "Scene", "CameraPrincipale"})) {
                        return false;
                    }
                } else if (key.second == "CameraMoverManagerModernWarfare") {
                    if (!Import(value, {"$", "Camera", "CameraMoverManager"})) {
                        return false;
                    }
                } else {
                    return false;
                }
                continue;
            } else {
                return false;
            }
            const auto *route = Transit(object, key);
            std::vector<const Object *> targets;
            if (!route || !References(value, route->type, targets) ||
                !std::all_of(targets.begin(), targets.end(), [&](const auto *target) {
                    return target->className == route->target;
                })) {
                return false;
            }
            pending.insert(pending.end(), targets.begin(), targets.end());
        }
        if (object.className == "TDepictionTemplate") {
            return names.size() == 2;
        }
        if (object.className == "TDepictionDescriptor") {
            return names.contains("SelectorId");
        }
        if (object.className == "TResourceMultiMaterialMesh") {
            return names.size() == 2;
        }
        return object.className == "TDepictionPylonSelector" && names.size() == 4;
    }

    const composition::Document &_document;
    bool _built = false;
    bool _valid = false;
    std::set<const Object *> _exclusive;
};

}
