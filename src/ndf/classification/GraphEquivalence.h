#pragma once

#include "DocumentProjection.h"
#include "RenderRules.h"
#include <deque>
#include <optional>
#include <set>
#include <tuple>

namespace wrg::ndf::classification {

class GraphEquivalence final {
public:
    static std::optional<std::uint32_t>
    Compare(const composition::Document &before, const composition::Document &after,
            const DocumentProjection::ImportNames &beforeImports,
            const DocumentProjection::ImportNames &afterImports, std::uint32_t blockedLabels) {
        if (beforeImports != afterImports || before.objects.size() > after.objects.size() ||
            before.objects.size() > MAXIMUM_OBJECTS || after.objects.size() > MAXIMUM_OBJECTS ||
            before.classes != after.classes || before.properties != after.properties ||
            !SameTemplate(before, after) || !before.originalTopologyUnique || !after.originalTopologyUnique) {
            return std::nullopt;
        }
        GraphEquivalence proof(before, after, blockedLabels);
        return proof.Prove() ? std::optional{proof._labels} : std::nullopt;
    }

private:
    using Object = composition::Document::Object;
    using Identity = composition::ObjectIdentity;
    using ReferenceKey = std::tuple<std::string_view, std::string_view, std::string_view,
                                    std::uint32_t, std::uint32_t, DocumentProjection::Digest>;
    static constexpr std::size_t MAXIMUM_OBJECTS = 1024 * 1024;
    static constexpr std::size_t MAXIMUM_STEPS = 8 * 1024 * 1024;

    GraphEquivalence(const composition::Document &before, const composition::Document &after,
                     std::uint32_t blockedLabels)
        : _before(before), _after(after), _renderBefore(before), _renderAfter(after), _blockedLabels(blockedLabels) {}

    static bool SameTemplate(const composition::Document &before, const composition::Document &after) {
        auto left = before.native.header;
        auto right = after.native.header;
        if (left.size() != 40 || right.size() != 40 ||
            before.native.sectionOrder != after.native.sectionOrder ||
            before.native.opaqueSections.size() != after.native.opaqueSections.size()) {
            return false;
        }
        std::fill(left.begin() + 12, left.begin() + 20, 0);
        std::fill(right.begin() + 12, right.begin() + 20, 0);
        std::fill(left.begin() + 32, left.begin() + 36, 0);
        std::fill(right.begin() + 32, right.begin() + 36, 0);
        if (left != right) {
            return false;
        }
        auto second = after.native.opaqueSections.begin();
        for (const auto &[tag, bytes] : before.native.opaqueSections) {
            if (tag != second->first || bytes.size() != second->second.size()) {
                return false;
            }
            if (tag == "CHNK") {
                if (bytes.size() < 8 ||
                    !std::equal(bytes.begin(), bytes.begin() + 4, second->second.begin()) ||
                    !std::equal(bytes.begin() + 8, bytes.end(), second->second.begin() + 8)) {
                    return false;
                }
            } else if (bytes != second->second) {
                return false;
            }
            ++second;
        }
        return true;
    }

    static bool CopySafe(const Object &object) {
        constexpr std::string_view CLASSES[]{
            "TModuleSelector", "TModuleSelectorFilter", "TModuleSelectorCondition_OR",
            "TModuleSelectorCondition_AND", "TModuleSelectorCondition_ParamEquals_Integer",
            "TModuleSelectorCondition_ParamEquals_Boolean", "TGroupeCombatModuleDescriptor",
            "TWeaponModelHolder", "TTimelyReceiverFactoryCarrier", "TDepictionTemplate",
            "TUniteBehaviourDescriptor", "TUnite_Gdc_AnimationFastAccessor",
            "TMultipleResourceAnimationMapHolder", "TResourceAnimationMapHolder", "THaloModuleDescriptor",
            "TModernWarfareDamageModuleDescriptor", "TModernWarfareCommonDamageDescriptor",
            "THierarchicalASEModelSkeletonMask", "TGfxDescriptorAnimation", "TGdcFastAccessKey",
            "TSoundDescriptorList", "TSoundDescriptor", "TSoundStream", "TSoundSettings",
            "TCompositeHappening", "TSoundHappening", "TDepictionDescriptor", "TResourceMultiMaterialMesh",
            "TCosmeticSkeletalAnimationOperatorDesc", "TCosmeticMovementSoundOperatorDesc",
            "TGhostManagerDescriptor", "TModernWarfareCadavreModuleDescriptor", "TPositionModuleDescriptor",
            "TActionDescriptorLaunchEffetOnSousMobile", "TPinnableValue", "TConstantInteger",
            "TConstantFloat", "TActionCall", "TConstantBool", "TSequencingActionHappening",
            "TSuppressDamagesEffects", "TPhysicalDamagesEffects", "TAdditionalMaterialTags",
            "TCosmeticHaloDesc", "TMetaCircleDrawer", "TViewVariantDescriptor", "TTypeUnitModuleDescriptor",
            "TCosmeticTorsoTwisterOperatorDesc", "TSubDepiction", "TDepictionPylonSelector",
            "TDepictionPylonSet", "TMultiPylonSet", "TMissileCarriageConnoisseur",
            "TMissileCarriageSubDepictionGenerator"};
        if (std::find(std::begin(CLASSES), std::end(CLASSES), object.className) == std::end(CLASSES)) {
            return false;
        }
        return std::none_of(object.properties.begin(), object.properties.end(),
                            [](const auto &property) { return property.first.second == "DescriptorId"; });
    }

    bool Prove() {
        auto after = _after.objects.begin();
        for (const auto &[identity, object] : _before.objects) {
            _ordinals.emplace(&object, static_cast<std::uint32_t>(_ordinals.size()));
            _anchors.emplace(after->first, identity);
            _mapped.emplace(&after->second, &object);
            _pending.emplace_back(&object, &after->second);
            if (_before.topology.contains(identity) != _after.topology.contains(after->first)) {
                return false;
            }
            if (_before.topology.contains(identity)) {
                _rooted.insert(&object);
            }
            ++after;
        }
        if (_before.exports.size() != _after.exports.size()) {
            return false;
        }
        auto right = _after.exports.begin();
        for (const auto &[name, target] : _before.exports) {
            const auto anchor = _anchors.find(right->second);
            if (name != right->first || anchor == _anchors.end() || anchor->second != target) {
                return false;
            }
            ++right;
        }
        std::vector<Identity> rootOrder;
        for (const auto &identity : _after.topology) {
            const auto anchor = _anchors.find(identity);
            if (anchor != _anchors.end()) {
                rootOrder.push_back(anchor->second);
            }
        }
        if (!std::equal(rootOrder.begin(), rootOrder.end(), _before.topology.begin(), _before.topology.end())) {
            return false;
        }
        while (true) {
            while (!_pending.empty()) {
                if (!Spend()) {
                    return false;
                }
                const auto [left, rightObject] = _pending.front();
                _pending.pop_front();
                if (!ObjectValues(*left, *rightObject)) {
                    return false;
                }
            }
            bool complete = true;
            for (const auto &[identity, object] : _after.objects) {
                if (!Spend()) {
                    return false;
                }
                complete &= _mapped.contains(&object) || _visual.contains(&object);
            }
            if (complete) {
                break;
            }
            if (!DiscoverCopies()) {
                return false;
            }
        }
        for (const auto &identity : _after.topology) {
            if (_anchors.contains(identity)) {
                continue;
            }
            const auto object = _after.objects.find(identity);
            if (object == _after.objects.end()) {
                return false;
            }
            const auto original = _mapped.find(&object->second);
            if (original == _mapped.end() || !_rooted.contains(original->second)) {
                return false;
            }
        }
        return true;
    }

    bool Spend(std::size_t count = 1) {
        if (count > _remaining) {
            _remaining = 0;
            return false;
        }
        _remaining -= count;
        return true;
    }

    const DocumentProjection::Digest *Shape(const composition::Document &document, const Object &object) {
        const auto cached = _shapes.find(&object);
        if (cached != _shapes.end()) {
            return &cached->second;
        }
        if (!Spend()) {
            return nullptr;
        }
        for (const auto &[key, value] : object.properties) {
            if (!Spend(1 + value.relocations.size())) {
                return nullptr;
            }
        }
        const auto added = _shapes.emplace(&object, DocumentProjection::CopyShape(document, object));
        return &added.first->second;
    }

    bool IndexReferences() {
        std::set<std::string_view> classes;
        for (const auto &[identity, object] : _after.objects) {
            if (!Spend()) {
                return false;
            }
            if (!_mapped.contains(&object) && !_visual.contains(&object) && CopySafe(object)) {
                classes.insert(object.className);
            }
        }
        for (const auto &[identity, object] : _before.objects) {
            if (!Spend()) {
                return false;
            }
            if (!classes.contains(object.className) || !CopySafe(object)) {
                continue;
            }
            const auto *shape = Shape(_before, object);
            if (!shape) {
                return false;
            }
            for (const auto &[key, value] : object.properties) {
                if (!Spend()) {
                    return false;
                }
                for (const auto &relocation : value.relocations) {
                    if (!Spend()) {
                        return false;
                    }
                    const auto *target = std::get_if<Identity>(&relocation.target);
                    if (!target) {
                        continue;
                    }
                    const auto found = _before.objects.find(*target);
                    if (found == _before.objects.end()) {
                        return false;
                    }
                    const ReferenceKey site{object.className, key.first, key.second, relocation.offset,
                                            _ordinals.at(&found->second), *shape};
                    _references[site].push_back(&object);
                }
            }
        }
        _indexed = true;
        return true;
    }

    const std::vector<const Object *> *Candidates(const Object &object) {
        const auto *shape = Shape(_after, object);
        if (!shape) {
            return nullptr;
        }
        const std::vector<const Object *> *result = nullptr;
        for (const auto &[key, value] : object.properties) {
            if (!Spend()) {
                return nullptr;
            }
            for (const auto &relocation : value.relocations) {
                if (!Spend()) {
                    return nullptr;
                }
                const auto *target = std::get_if<Identity>(&relocation.target);
                if (!target) {
                    continue;
                }
                const auto found = _after.objects.find(*target);
                if (found == _after.objects.end()) {
                    return nullptr;
                }
                const auto known = _mapped.find(&found->second);
                if (known == _mapped.end()) {
                    continue;
                }
                const ReferenceKey site{object.className, key.first, key.second, relocation.offset,
                                        _ordinals.at(known->second), *shape};
                const auto bucket = _references.find(site);
                if (bucket == _references.end()) {
                    return nullptr;
                }
                if (!result || bucket->second.size() < result->size()) {
                    result = &bucket->second;
                }
            }
        }
        return result;
    }

    bool Candidate(const Object &before, const Object &after) {
        if (before.className != after.className || before.properties.size() != after.properties.size()) {
            return false;
        }
        auto rightProperty = after.properties.begin();
        for (const auto &[key, value] : before.properties) {
            if (!Spend() || key != rightProperty->first) {
                return false;
            }
            const auto &other = rightProperty->second;
            ++rightProperty;
            if (value.type != other.type || value.bytes != other.bytes ||
                value.relocations.size() != other.relocations.size()) {
                return false;
            }
            for (std::size_t index = 0; index < value.relocations.size(); ++index) {
                if (!Spend()) {
                    return false;
                }
                const auto &left = value.relocations[index];
                const auto &right = other.relocations[index];
                if (left.offset != right.offset || left.target.index() != right.target.index()) {
                    return false;
                }
                if (const auto *identity = std::get_if<Identity>(&left.target)) {
                    const auto original = _before.objects.find(*identity);
                    const auto effective = _after.objects.find(std::get<Identity>(right.target));
                    if (original == _before.objects.end() || effective == _after.objects.end() ||
                        original->second.className != effective->second.className) {
                        return false;
                    }
                    const auto known = _mapped.find(&effective->second);
                    if (known != _mapped.end() && known->second != &original->second) {
                        return false;
                    }
                } else if (left.target != right.target) {
                    return false;
                }
            }
        }
        return true;
    }

    bool DiscoverCopies() {
        if (!_indexed && !IndexReferences()) {
            return false;
        }
        bool progress = false;
        for (const auto &[identity, object] : _after.objects) {
            if (!Spend()) {
                return false;
            }
            if (_mapped.contains(&object) || _visual.contains(&object) || !CopySafe(object)) {
                continue;
            }
            const auto *candidates = Candidates(object);
            if (!candidates) {
                continue;
            }
            const Object *match = nullptr;
            for (const auto *candidate : *candidates) {
                if (!Spend()) {
                    return false;
                }
                if (!Candidate(*candidate, object)) {
                    continue;
                }
                if (match) {
                    match = nullptr;
                    break;
                }
                match = candidate;
            }
            if (match) {
                _mapped.emplace(&object, match);
                _pending.emplace_back(match, &object);
                progress = true;
            }
        }
        return progress;
    }

    bool ObjectValues(const Object &before, const Object &after) {
        if (before.className != after.className) {
            return false;
        }
        auto left = before.properties.begin();
        auto right = after.properties.begin();
        while (left != before.properties.end() || right != after.properties.end()) {
            if (!_remaining) {
                return false;
            }
            --_remaining;
            const bool haveLeft = left != before.properties.end() &&
                (right == after.properties.end() || left->first <= right->first);
            const bool haveRight = right != after.properties.end() &&
                (left == before.properties.end() || right->first <= left->first);
            const auto &key = haveLeft ? left->first : right->first;
            const auto *oldValue = haveLeft ? &left->second : nullptr;
            const auto *newValue = haveRight ? &right->second : nullptr;
            const bool pod = before.className == "TDepictionPylonSet" && key.first == before.className &&
                key.second == "IsPod" && RenderRules::Boolean(oldValue) && RenderRules::Boolean(newValue) &&
                _renderBefore.Exclusive(before) && _renderAfter.Exclusive(after);
            if (!pod && (!oldValue || !newValue || !Property(before, after, key, *oldValue, *newValue))) {
                return false;
            }
            if (haveLeft) {
                ++left;
            }
            if (haveRight) {
                ++right;
            }
        }
        return true;
    }

    bool Property(const Object &before, const Object &after, const composition::LayerDelta::Property &key,
                  const composition::PortableValue &oldValue, const composition::PortableValue &newValue) {
        if (PropertyRules::Neutral(before.className, key, oldValue, _blockedLabels) &&
            PropertyRules::Neutral(after.className, key, newValue, _blockedLabels)) {
            if (oldValue != newValue) {
                _labels |= PropertyRules::Label(before.className, key);
            }
            return true;
        }
        if (key.first == before.className && oldValue != newValue) {
            if (before.className == "TResourceMultiMaterialMesh" && key.second == "FileName" &&
                RenderRules::MeshPath(oldValue) && RenderRules::MeshPath(newValue) &&
                _renderBefore.Exclusive(before) && _renderAfter.Exclusive(after)) {
                return true;
            }
            if (before.className == "TDepictionPylonSet" && key.second == "Pylons" &&
                _renderBefore.Exclusive(before) && _renderAfter.Exclusive(after)) {
                std::set<const Object *> previous, current;
                if (_renderBefore.Pylons(oldValue, previous, _remaining, true) &&
                    _renderAfter.Pylons(newValue, current, _remaining)) {
                    _visual.insert(current.begin(), current.end());
                    return true;
                }
            }
            const bool meshSite = key.second == "MeshDescriptor" &&
                (before.className == "TMissileCarriageConnoisseur" ||
                 (before.className == "TDepictionDescriptor" &&
                  _renderBefore.Exclusive(before) && _renderAfter.Exclusive(after)));
            if (meshSite && MeshTerminal(oldValue, newValue)) {
                return true;
            }
            if (before.className == "TMissileCarriageSubDepictionGenerator" &&
                key.second == "MissileCarriageConnoisseur" &&
                _renderBefore.Exclusive(before) && _renderAfter.Exclusive(after) &&
                Carriage(oldValue, newValue)) {
                return true;
            }
        }
        return Value(oldValue, newValue);
    }

    bool MeshTerminal(const composition::PortableValue &before, const composition::PortableValue &after) {
        const auto *left = RenderRules::Local(_before, before);
        const auto *right = RenderRules::Local(_after, after);
        if (!left || !right || left->className != "TResourceMultiMaterialMesh" ||
            right->className != left->className || left->properties.size() != right->properties.size() ||
            left->properties.empty() || left->properties.size() > 2 ||
            (!_mapped.contains(right) && !_renderAfter.Exclusive(*right))) {
            return false;
        }
        const auto key = composition::LayerDelta::Property{left->className, "FileName"};
        const auto oldPath = left->properties.find(key);
        const auto newPath = right->properties.find(key);
        if (oldPath == left->properties.end() || newPath == right->properties.end() ||
            !RenderRules::MeshPath(oldPath->second) || !RenderRules::MeshPath(newPath->second)) {
            return false;
        }
        auto second = right->properties.begin();
        for (const auto &[property, value] : left->properties) {
            if (!_remaining || property != second->first) {
                return false;
            }
            --_remaining;
            if (property != key && (property.first != left->className || property.second != "UsefulnessMask" ||
                                    value.type != 3 || value.bytes.size() != 4 || !value.relocations.empty() ||
                                    value != second->second)) {
                return false;
            }
            ++second;
        }
        _mapped.try_emplace(right, left);
        _visual.insert(right);
        return true;
    }

    bool Carriage(const composition::PortableValue &before, const composition::PortableValue &after) {
        const auto *left = RenderRules::Local(_before, before);
        const auto *right = RenderRules::Local(_after, after);
        if (!left || !right || left->className != "TMissileCarriageConnoisseur" ||
            right->className != left->className || left->properties.size() != 3 ||
            right->properties.size() != 3) {
            return false;
        }
        const auto mesh = composition::LayerDelta::Property{left->className, "MeshDescriptor"};
        const auto pylons = composition::LayerDelta::Property{left->className, "PylonSet"};
        const auto weapons = composition::LayerDelta::Property{left->className, "WeaponInfos"};
        for (const auto &key : {mesh, pylons, weapons}) {
            if (left->properties.find(key) == left->properties.end() ||
                right->properties.find(key) == right->properties.end()) {
                return false;
            }
        }
        const auto *oldPylons = RenderRules::Local(_before, left->properties.at(pylons));
        const auto *newPylons = RenderRules::Local(_after, right->properties.at(pylons));
        if (!oldPylons || !newPylons || oldPylons->className != "TMultiPylonSet" ||
            newPylons->className != oldPylons->className ||
            !MeshTerminal(left->properties.at(mesh), right->properties.at(mesh)) ||
            !Value(left->properties.at(pylons), right->properties.at(pylons)) ||
            !WeaponInfos(left->properties.at(weapons), right->properties.at(weapons))) {
            return false;
        }
        _visual.insert(right);
        return true;
    }

    bool WeaponInfos(const composition::PortableValue &before, const composition::PortableValue &after) {
        if (before.relocations.size() > _remaining || after.relocations.size() > _remaining) {
            return false;
        }
        std::vector<const Object *> left, right;
        if (!_renderBefore.LocalList(before, left) || !_renderAfter.LocalList(after, right) ||
            left.size() != right.size()) {
            return false;
        }
        for (std::size_t index = 0; index < left.size(); ++index) {
            if (!_remaining || !WeaponInfo(*left[index], *right[index])) {
                return false;
            }
            --_remaining;
        }
        _visual.insert(right.begin(), right.end());
        return true;
    }

    static bool WeaponInfo(const Object &before, const Object &after) {
        if (before.className != "TMissileCarriageWeaponInfo" || after.className != before.className ||
            before.properties.size() != 3 || after.properties.size() != 3) {
            return false;
        }
        auto right = after.properties.begin();
        for (const auto &[key, value] : before.properties) {
            const auto type = key.second == "MissileType" ? 2u :
                (key.second == "WeaponIndex" || key.second == "Count") ? 3u : UINT32_MAX;
            if (key.first != before.className || key != right->first || value.type != type ||
                value.bytes.size() != 4 || !value.relocations.empty() || value != right->second) {
                return false;
            }
            ++right;
        }
        return true;
    }

    bool Value(const composition::PortableValue &before, const composition::PortableValue &after) {
        if (before.type != after.type || before.bytes != after.bytes ||
            before.relocations.size() != after.relocations.size()) {
            return false;
        }
        for (std::size_t index = 0; index < before.relocations.size(); ++index) {
            if (!_remaining) {
                return false;
            }
            --_remaining;
            const auto &left = before.relocations[index];
            const auto &right = after.relocations[index];
            if (left.offset != right.offset || left.target.index() != right.target.index()) {
                return false;
            }
            if (const auto *identity = std::get_if<Identity>(&left.target)) {
                const auto original = _before.objects.find(*identity);
                const auto effective = _after.objects.find(std::get<Identity>(right.target));
                if (original == _before.objects.end() || effective == _after.objects.end()) {
                    return false;
                }
                const auto mapped = _mapped.find(&effective->second);
                if (mapped != _mapped.end()) {
                    if (mapped->second != &original->second) {
                        return false;
                    }
                } else {
                    if (!CopySafe(original->second) || original->second.className != effective->second.className) {
                        return false;
                    }
                    _mapped.emplace(&effective->second, &original->second);
                    _pending.emplace_back(&original->second, &effective->second);
                }
            } else if (left.target != right.target) {
                return false;
            }
        }
        return true;
    }

    const composition::Document &_before;
    const composition::Document &_after;
    RenderRules _renderBefore;
    RenderRules _renderAfter;
    std::uint32_t _blockedLabels = 0;
    std::uint32_t _labels = 0;
    std::size_t _remaining = MAXIMUM_STEPS;
    bool _indexed = false;
    std::map<const Object *, std::uint32_t> _ordinals;
    std::map<ReferenceKey, std::vector<const Object *>> _references;
    std::map<const Object *, DocumentProjection::Digest> _shapes;
    std::map<Identity, Identity> _anchors;
    std::map<const Object *, const Object *> _mapped;
    std::set<const Object *> _rooted;
    std::set<const Object *> _visual;
    std::deque<std::pair<const Object *, const Object *>> _pending;
};

}
