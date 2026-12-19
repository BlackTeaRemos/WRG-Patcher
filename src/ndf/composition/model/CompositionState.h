#pragma once

#include "BaselineIdentity.h"
#include "ValueCorrespondence.h"
#include "ValueReferenceResolver.h"
#include "CompositionConflict.h"
#include "AuthoredEquivalence.h"
#include "StageIdentity.h"
#include <deque>
#include <limits>
#include <memory>
#include <tuple>
#include <span>

namespace wrg::ndf::composition {

class CompositionState final : public ReferenceEvidence {
public:
    struct Binding {
        ObjectIdentity authored;
        ObjectIdentity instance;
        bool transparent = false;
    };

    CompositionState(const Document &pristine, const Document &effective, const BaselineIdentity &identities,
                     Document &output, std::span<const LayerDelta> layers)
        : _pristine(pristine), _effective(effective), _identities(identities), _output(output) {
        AuthoredEquivalence::Protected protectedObjects;
        AuthoredEquivalence::OriginProtection protectedOrigins;
        for (const auto &layer : layers) {
            for (const auto &[identity, change] : layer.objects) {
                _definitionOwners.try_emplace(identity, layer.modId);
                if (!change.deleted) {
                    const auto [entry, inserted] = _definitions.emplace(identity, &change);
                    if (!inserted && entry->second->className != change.className) {
                        throw std::runtime_error("Contradictory identity: layers declare incompatible object classes");
                    }
                    if (!inserted && identity.kind == ObjectIdentity::Kind::ADDED) {
                        protectedObjects.insert(identity);
                    }
                } else if (identity.kind == ObjectIdentity::Kind::VANILLA) {
                    protectedOrigins[layer.modId].insert(identity.origin);
                } else {
                    protectedObjects.insert(identity);
                }
            }
            for (const auto &[name, target] : layer.exports) {
                const auto before = pristine.exports.find(name);
                if (before != pristine.exports.end() && (!target || *target != before->second)) {
                    protectedOrigins[layer.modId].insert(before->second.origin);
                }
                if (target && target->kind == ObjectIdentity::Kind::ADDED) {
                    protectedObjects.insert(*target);
                }
            }
            for (const auto &[identity, present] : layer.topology) {
                if (!present && identity.kind == ObjectIdentity::Kind::VANILLA) {
                    protectedOrigins[layer.modId].insert(identity.origin);
                } else if (identity.kind == ObjectIdentity::Kind::ADDED) {
                    protectedObjects.insert(identity);
                }
            }
        }
        _equivalence = std::make_unique<AuthoredEquivalence>(pristine, _definitions, std::move(protectedObjects),
                                                             AuthoredEquivalence::DEFAULT_MAXIMUM_PAIRS,
                                                             std::move(protectedOrigins));
        for (const auto &[name, identity] : pristine.exports) {
            std::string text;
            for (const auto &token : name) {
                if (!text.empty()) {
                    text += "/";
                }
                text += token;
            }
            _exports.emplace(identity.origin, std::move(text));
            _exportPaths[identity.origin].push_back(name);
        }
        for (const auto &[identity, definition] : _definitions) {
            if (identity.kind == ObjectIdentity::Kind::ADDED) {
                ReserveAdded(identity, definition->className);
            }
        }
        for (const auto &root : pristine.topology) {
            for (const auto &candidate : identities.Candidates(root.origin)) {
                if (effective.topology.contains(candidate)) {
                    ++_rootOwners[candidate];
                }
            }
        }
    }

    class PropertyResolver final : public ValueReferenceResolver {
    public:
        PropertyResolver(CompositionState &state, const ObjectIdentity &authored, const ObjectIdentity &instance,
                         const LayerDelta::Property &property)
            : _state(state), _authored(authored), _instance(instance), _property(property) {}
        bool Transparent(const PortableValue *original, const PortableValue &replacement,
                         std::uint32_t pristineOffset) const override {
            if (!Origin(_authored) || !original) {
                return false;
            }
            try {
                return _state.Transparent(*original, replacement);
            } catch (const std::exception &error) {
                throw std::runtime_error("authored-lineage property=" + _property.first + "." + _property.second +
                                         " pristine-container-offset=" + std::to_string(pristineOffset) +
                                         " reason=" + error.what());
            }
        }
        void Replace(PortableValue &value, const PortableValue *original, const PortableValue *current,
                     std::uint32_t pristineOffset) override {
            _state.Replace(value, original, current, _authored, _instance, _property, pristineOffset);
        }
        void Rewire(PortableValue &current, const PortableValue &original,
                    const std::map<std::uint32_t, ObjectIdentity> &changes, std::uint32_t pristineOffset) override {
            _state.Rewire(current, original, changes, _authored, _instance, _property, pristineOffset);
        }
        void Validate(const PortableValue *current, const PortableValue &original,
                      const std::map<std::uint32_t, ObjectIdentity> &changes, std::uint32_t pristineOffset) override {
            _state.ResolveRewire(current, original, changes, _authored, _instance, _property, pristineOffset);
        }
        PortableValue Key(const PortableValue &value, bool authored) const override {
            return _state.NormalizeKey(value, authored);
        }
        std::vector<PortableValue> Keys(const MapEntries &pristine, const MapEntries &current) const override {
            return _state.ReconcileKeys(pristine, current);
        }

    private:
        CompositionState &_state;
        ObjectIdentity _authored;
        ObjectIdentity _instance;
        LayerDelta::Property _property;
    };

    const Document::Object *Original(const ObjectIdentity &identity) const {
        const auto origin = Origin(identity);
        if (!origin) {
            return nullptr;
        }
        const auto found = _pristine.objects.find(ObjectIdentity::Vanilla(*origin));
        if (found == _pristine.objects.end()) {
            throw std::runtime_error("NDF layer origin is outside its pristine reference");
        }
        return &found->second;
    }

    const Document::Object *Initial(const ObjectIdentity &instance) const {
        const auto found = _effective.objects.find(Seed(instance));
        return found == _effective.objects.end() ? nullptr : &found->second;
    }

    void ReserveAdded(const ObjectIdentity &identity, const std::string &className) {
        if (_added.contains(identity)) {
            return;
        }
        const auto instance = Allocate(identity, {}, std::nullopt);
        _added.emplace(identity, instance);
        _output.objects.emplace(instance, Document::Object{className, {}});
    }

    std::vector<ObjectIdentity> Targets(const ObjectIdentity &identity, bool write, bool includeForks = true) {
        if (identity.kind == ObjectIdentity::Kind::ADDED) {
            const auto found = _added.find(identity);
            if (found == _added.end()) {
                throw std::runtime_error("Unresolved identity: added object has no declaration");
            }
            return {found->second};
        }
        if (identity.kind == ObjectIdentity::Kind::FORK) {
            std::vector<ObjectIdentity> result;
            const auto found = _forks.find(identity);
            if (found != _forks.end()) {
                for (const auto &[seed, instance] : found->second) {
                    if (_output.objects.contains(instance)) {
                        result.push_back(instance);
                    }
                }
            }
            return result;
        }
        if (identity.kind != ObjectIdentity::Kind::VANILLA) {
            throw std::runtime_error("NDF layer claims an internal physical instance");
        }
        if (_deleted.contains(identity.origin)) {
            throw std::runtime_error("Conflicting authored changes: required logical object was deleted");
        }
        const auto candidates = _identities.Candidates(identity.origin);
        if (candidates.empty()) {
            throw std::runtime_error(IdentityFailure(identity.origin));
        }
        std::vector<ObjectIdentity> result;
        for (const auto &candidate : candidates) {
            const auto instance = write ? EnsureAlias(identity.origin, candidate) : Alias(identity.origin, candidate);
            if (_output.objects.contains(instance)) {
                result.push_back(instance);
            }
        }
        if (includeForks) {
            const auto found = _originForks.find(identity.origin);
            if (found != _originForks.end()) {
                for (const auto &instance : found->second) {
                    if (_output.objects.contains(instance)) {
                        result.push_back(instance);
                    }
                }
            }
        }
        std::sort(result.begin(), result.end());
        result.erase(std::unique(result.begin(), result.end()), result.end());
        if (result.empty()) {
            throw std::runtime_error("Conflicting authored changes: every required effective instance was deleted");
        }
        return result;
    }

    void Delete(const ObjectIdentity &identity) {
        if (identity.kind != ObjectIdentity::Kind::VANILLA) {
            throw std::runtime_error("NDF deletion requires a pristine object");
        }
        const auto targets = Targets(identity, true, false);
        FlushAliases();
        for (const auto &target : targets) {
            _output.objects.erase(target);
        }
        _deleted.insert(identity.origin);
    }

    void FlushAliases() {
        using Source = std::tuple<std::uint32_t, ObjectIdentity, LayerDelta::Property>;
        std::map<Source, std::map<std::uint32_t, ObjectIdentity>> redirects;
        std::map<ObjectIdentity, ObjectIdentity> rootReplacements;
        while (!_pendingAliases.empty()) {
            auto [origin, seed] = std::move(_pendingAliases.front());
            _pendingAliases.pop_front();
            const auto replacement = Alias(origin, seed);
            for (const auto &incoming : _identities.Incoming(origin, seed)) {
                EnsureAlias(incoming.sourceOrigin, incoming.sourceInstance);
                redirects[{incoming.sourceOrigin, incoming.sourceInstance, incoming.property}].insert_or_assign(
                    incoming.pristineOffset, replacement);
            }
            if (const auto exports = _exportPaths.find(origin); exports != _exportPaths.end()) {
                for (const auto &name : exports->second) {
                    const auto found = _output.exports.find(name);
                    if (found != _output.exports.end() && found->second == seed) {
                        found->second = replacement;
                    }
                }
            }
            if (_pristine.topology.contains(ObjectIdentity::Vanilla(origin)) && _output.topology.contains(seed)) {
                const auto owners = _rootOwners.find(seed);
                if (owners == _rootOwners.end() || owners->second != 1) {
                    throw std::runtime_error(
                        "Ambiguous occurrence: deduplicated root has multiple logical topology owners");
                }
                rootReplacements.emplace(seed, replacement);
            }
        }
        if (!rootReplacements.empty()) {
            Topology topology;
            for (const auto &root : _output.topology) {
                const auto found = rootReplacements.find(root);
                topology.insert(found == rootReplacements.end() ? root : found->second);
            }
            _output.topology = std::move(topology);
        }
        for (const auto &[source, replacements] : redirects) {
            const auto &[origin, seed, property] = source;
            const auto &originalObject = _pristine.objects.at(ObjectIdentity::Vanilla(origin));
            const auto original = originalObject.properties.find(property);
            if (original == originalObject.properties.end()) {
                continue;
            }
            for (const auto &sourceInstance : CurrentOwners(origin, seed)) {
                auto object = _output.objects.find(sourceInstance);
                if (object == _output.objects.end()) {
                    continue;
                }
                const auto previous = object->second.properties.find(property);
                if (previous == object->second.properties.end()) {
                    continue;
                }
                auto value = previous->second;
                const auto matches = MatchOccurrences(original->second, &value, ObjectIdentity::Vanilla(origin),
                                                      sourceInstance, property, 0);
                bool changed = false;
                for (const auto &[offset, target] : replacements) {
                    const auto match = matches.find(offset);
                    if (match == matches.end() || match->second.status != ReferenceStatus::MATCHED ||
                        !match->second.effectiveOffset) {
                        const auto edits = _authoredFields.find(sourceInstance);
                        const bool authoredRemoval = edits != _authoredFields.end() &&
                                                     edits->second.contains(property) && match != matches.end() &&
                                                     (match->second.status == ReferenceStatus::REMOVED ||
                                                      match->second.status == ReferenceStatus::INCOMPATIBLE ||
                                                      match->second.status == ReferenceStatus::CONTRADICTORY);
                        if (authoredRemoval) {
                            continue;
                        }
                        throw std::runtime_error("Ownership redirection failed for " + Describe(origin) +
                                                 " property=" + property.first + "." + property.second + "; " +
                                                 Conflict(match == matches.end() ? nullptr : &match->second,
                                                          original->second, &value, offset, 0));
                    }
                    auto *site = Relocation(value, *match->second.effectiveOffset);
                    auto *current = site ? std::get_if<ObjectIdentity>(&site->target) : nullptr;
                    if (current && *current == Seed(target)) {
                        *current = target;
                        changed = true;
                    }
                }
                if (changed) {
                    const auto initial = Initial(sourceInstance);
                    object->second.properties.insert_or_assign(property, std::move(value),
                                                               initial ? &initial->properties : nullptr);
                }
            }
        }
    }

    ObjectIdentity Resolve(const ObjectIdentity &identity) {
        if (identity.kind == ObjectIdentity::Kind::ADDED) {
            const auto found = _added.find(identity);
            if (found == _added.end()) {
                throw std::runtime_error("Unresolved identity: referenced added object has no declaration");
            }
            return found->second;
        }
        if (identity.kind == ObjectIdentity::Kind::FORK) {
            const auto found = _forks.find(identity);
            if (found != _forks.end() && found->second.size() == 1) {
                return found->second.begin()->second;
            }
        }
        const auto origin = Origin(identity);
        if (!origin || _deleted.contains(*origin)) {
            throw std::runtime_error(
                "Conflicting authored changes: reference requires a deleted or invalid logical identity");
        }
        const auto candidates = _identities.Candidates(*origin);
        if (candidates.size() != 1) {
            throw std::runtime_error(candidates.empty()
                                         ? IdentityFailure(*origin)
                                         : "Ambiguous occurrence: reference has multiple effective owners; " +
                                               _identities.Describe(*origin));
        }
        const auto current = Alias(*origin, candidates.front());
        return identity.kind == ObjectIdentity::Kind::FORK ? Fork(identity, current) : current;
    }

    void ApplyTopology(const std::map<ObjectIdentity, bool> &changes) {
        std::set<ObjectIdentity> removed;
        std::vector<ObjectIdentity> added;
        for (const auto &[identity, present] : changes) {
            if (present == _pristine.topology.contains(identity)) {
                continue;
            }
            if (present) {
                added.push_back(Resolve(identity));
                continue;
            }
            if (identity.kind == ObjectIdentity::Kind::VANILLA) {
                const auto candidates = _identities.Candidates(identity.origin);
                if (candidates.empty()) {
                    throw std::runtime_error("Unresolved identity: topology removal has no effective correspondence");
                }
                for (const auto &candidate : candidates) {
                    removed.insert(Alias(identity.origin, candidate));
                }
            } else if (identity.kind == ObjectIdentity::Kind::ADDED) {
                const auto found = _added.find(identity);
                if (found != _added.end()) {
                    removed.insert(found->second);
                }
            } else {
                const auto found = _forks.find(identity);
                if (found != _forks.end()) {
                    for (const auto &[seed, instance] : found->second) {
                        removed.insert(instance);
                    }
                }
            }
        }
        Topology topology;
        for (const auto &root : _output.topology) {
            if (!removed.contains(root)) {
                topology.insert(root);
            }
        }
        for (const auto &root : added) {
            topology.insert(root);
        }
        _output.topology = std::move(topology);
    }

    void MarkChanged(const ObjectIdentity &instance, const LayerDelta::Property &property) {
        _authoredFields[instance].insert(property);
    }

    void PrepareInstance(const ObjectIdentity &instance) {
        const auto inherited = _inheritedFrom.find(instance);
        if (inherited == _inheritedFrom.end()) {
            return;
        }
        const auto source = _output.objects.find(inherited->second);
        if (source == _output.objects.end()) {
            throw std::runtime_error("Conflicting authored changes: scoped inheritance source was deleted");
        }
        _output.objects.at(instance) = source->second;
        if (const auto fields = _authoredFields.find(inherited->second); fields != _authoredFields.end()) {
            _authoredFields[instance] = fields->second;
        }
        InheritReferenceHistory(inherited->second, instance);
        _inheritedFrom.erase(inherited);
    }

    bool TakeFork(Binding &binding) {
        if (_newForks.empty()) {
            return false;
        }
        binding = std::move(_newForks.front());
        _newForks.pop_front();
        return true;
    }

    void QueueFork(const ObjectIdentity &authored) {
        const auto found = _forks.find(authored);
        if (found != _forks.end()) {
            for (const auto &[seed, instance] : found->second) {
                _newForks.push_back({authored, instance});
            }
        }
    }

    std::string Describe(std::uint32_t origin) const {
        const auto found = _pristine.objects.find(ObjectIdentity::Vanilla(origin));
        std::string result = "pristine#" + std::to_string(origin);
        if (found == _pristine.objects.end()) {
            return result;
        }
        result += " " + found->second.className;
        if (const auto name = _exports.find(origin); name != _exports.end()) {
            result += " export=" + name->second;
        }
        for (const auto &[property, value] : found->second.properties) {
            if (property.second == "DescriptorId" && value.type == 0x1a && value.bytes.size() == 16) {
                constexpr char HEX[] = "0123456789abcdef";
                result += " DescriptorId=";
                for (const auto byte : value.bytes) {
                    result += HEX[byte >> 4];
                    result += HEX[byte & 15];
                }
            }
        }
        return result;
    }

    static std::string InstanceName(const ObjectIdentity &identity) {
        return std::to_string(static_cast<unsigned>(identity.kind)) + ":" + std::to_string(identity.origin) +
               (identity.owner.empty() ? "" : ":" + identity.owner) +
               (identity.local.empty() ? "" : ":" + identity.local);
    }

    bool Related(const ObjectIdentity &pristine, const ObjectIdentity &effective) const override {
        const auto origin = Origin(pristine);
        if (!origin) {
            return false;
        }
        const auto info = _instances.find(effective);
        if (info != _instances.end() && info->second.origin) {
            return *info->second.origin == *origin;
        }
        return _identities.Related(ObjectIdentity::Vanilla(*origin), Seed(effective));
    }

    bool Compatible(const ObjectIdentity &pristine, const ObjectIdentity &effective) const override {
        const auto origin = Origin(pristine);
        const auto info = _instances.find(effective);
        if (origin && info != _instances.end() && info->second.origin && *info->second.origin != *origin) {
            return false;
        }
        if (info != _instances.end() && !info->second.origin) {
            return false;
        }
        return _identities.Compatible(pristine, Seed(effective));
    }

    std::string_view ClassName(const ObjectIdentity &identity, bool pristine) const override {
        if (pristine) {
            const auto origin = Origin(identity);
            if (origin) {
                const auto found = _pristine.objects.find(ObjectIdentity::Vanilla(*origin));
                if (found != _pristine.objects.end()) {
                    return found->second.className;
                }
            }
        } else {
            const auto found = _output.objects.find(identity);
            if (found != _output.objects.end()) {
                return found->second.className;
            }
        }
        return {};
    }

    std::optional<std::string> IdentityKey(const ObjectIdentity &identity, bool pristine) const override {
        if (pristine) {
            return _identities.IdentityKey(identity, true);
        }
        const auto info = _instances.find(identity);
        if (info != _instances.end() && info->second.origin) {
            return _identities.IdentityKey(ObjectIdentity::Vanilla(*info->second.origin), true);
        }
        if (info != _instances.end()) {
            return std::string("authored-object:") + InstanceName(info->second.authored);
        }
        return _identities.IdentityKey(Seed(identity), false);
    }

    std::size_t Shape(const ObjectIdentity &identity, bool pristine) const override {
        if (!pristine && !_effective.objects.contains(Seed(identity))) {
            return 0;
        }
        return _identities.Shape(pristine ? identity : Seed(identity), pristine);
    }

    bool EqualShape(const ObjectIdentity &pristine, const ObjectIdentity &effective) const override {
        const auto current = _output.objects.find(effective);
        const auto initial = _effective.objects.find(Seed(effective));
        if (current == _output.objects.end() || initial == _effective.objects.end() ||
            current->second.className != initial->second.className ||
            current->second.properties != initial->second.properties) {
            return false;
        }
        return _identities.EqualShape(pristine, Seed(effective));
    }

    void RelatedTargets(const ObjectIdentity &pristine, std::vector<ObjectIdentity> &output) const override {
        const auto origin = Origin(pristine);
        if (!origin) {
            return;
        }
        for (const auto &candidate : _identities.Candidates(*origin)) {
            output.push_back(Alias(*origin, candidate));
            if (Alias(*origin, candidate) != candidate) {
                output.push_back(candidate);
            }
        }
        const auto forks = _originForks.find(*origin);
        if (forks != _originForks.end()) {
            output.insert(output.end(), forks->second.begin(), forks->second.end());
        }
    }

private:
    struct Instance {
        ObjectIdentity authored;
        ObjectIdentity seed;
        std::optional<std::uint32_t> origin;
    };

    class AuthoringEvidence final : public ReferenceEvidence {
    public:
        AuthoringEvidence(const CompositionState &state, const PortableValue &original, const PortableValue &authored)
            : _state(state) {
            std::map<std::size_t, std::set<std::uint32_t>> originals;
            std::map<std::size_t, std::set<ObjectIdentity>> copies;
            for (const auto &relocation : original.relocations) {
                if (const auto identity = std::get_if<ObjectIdentity>(&relocation.target)) {
                    if (const auto origin = Origin(*identity)) {
                        originals[_state._equivalence->Shape(*identity, true)].insert(*origin);
                    }
                }
            }
            for (const auto &relocation : authored.relocations) {
                if (const auto identity = std::get_if<ObjectIdentity>(&relocation.target)) {
                    if (const auto origin = Origin(*identity)) {
                        _targets[*origin].insert(*identity);
                    } else if (identity->kind == ObjectIdentity::Kind::ADDED) {
                        copies[_state._equivalence->Shape(*identity, false)].insert(*identity);
                    }
                }
            }
            constexpr std::size_t MAX_LOCAL_CANDIDATES = 16;
            for (const auto &[shape, candidates] : copies) {
                const auto before = originals.find(shape);
                if (before == originals.end()) {
                    continue;
                }
                for (const auto &added : candidates) {
                    if (before->second.size() > MAX_LOCAL_CANDIDATES) {
                        _unresolvedCopies.insert(added);
                        continue;
                    }
                    std::optional<std::uint32_t> unique;
                    bool ambiguous = false;
                    for (const auto origin : before->second) {
                        if (_state._equivalence->Copied(origin, added)) {
                            _possibleCopies.insert(added);
                            ambiguous |= unique.has_value();
                            unique = origin;
                        }
                    }
                    if (unique && !ambiguous) {
                        _targets[*unique].insert(added);
                        _copyOrigins.emplace(added, *unique);
                    }
                }
            }
        }
        std::optional<std::uint32_t> CopyOrigin(const ObjectIdentity &identity) const {
            const auto found = _copyOrigins.find(identity);
            return found == _copyOrigins.end() ? std::nullopt : std::optional(found->second);
        }
        bool RequiresCopyOccurrence(const ObjectIdentity &identity) const {
            return _possibleCopies.contains(identity) || _unresolvedCopies.contains(identity);
        }
        bool Related(const ObjectIdentity &left, const ObjectIdentity &right) const override {
            const auto first = Origin(left), second = Origin(right);
            if (first && second) {
                return first == second;
            }
            const auto found = _copyOrigins.find(right);
            return first && found != _copyOrigins.end() && *first == found->second;
        }
        bool Compatible(const ObjectIdentity &left, const ObjectIdentity &right) const override {
            if (ClassName(left, true) != ClassName(right, false)) {
                return false;
            }
            const auto first = IdentityKey(left, true), second = IdentityKey(right, false);
            return !first || !second || *first == *second;
        }
        std::string_view ClassName(const ObjectIdentity &identity, bool pristine) const override {
            return _state._equivalence->ClassName(identity, pristine);
        }
        std::optional<std::string> IdentityKey(const ObjectIdentity &identity, bool) const override {
            const auto origin = Origin(identity);
            return origin ? _state.IdentityKey(ObjectIdentity::Vanilla(*origin), true) : std::nullopt;
        }
        std::size_t Shape(const ObjectIdentity &identity, bool pristine) const override {
            return _state._equivalence->Shape(identity, pristine);
        }
        bool EqualShape(const ObjectIdentity &left, const ObjectIdentity &right) const override {
            return _state._equivalence->EqualShape(left, right);
        }
        void RelatedTargets(const ObjectIdentity &pristine, std::vector<ObjectIdentity> &output) const override {
            const auto found = _targets.find(pristine.origin);
            if (found != _targets.end()) {
                output.insert(output.end(), found->second.begin(), found->second.end());
            }
        }
        bool ProveUnchangedRegion(const PortableValue &before, const PortableValue &after,
                                  std::span<const ReferenceOccurrencePair> pairs, bool interchangeable) const override {
            if (interchangeable) {
                return false;
            }
            for (const auto &pair : pairs) {
                const auto first = Relocation(before, pair.pristineOffset);
                const auto second = Relocation(after, pair.effectiveOffset);
                const auto expected = first ? std::get_if<ObjectIdentity>(&first->target) : nullptr;
                const auto authored = second ? std::get_if<ObjectIdentity>(&second->target) : nullptr;
                if (!expected || !authored) {
                    return false;
                }
                if (authored->kind == ObjectIdentity::Kind::ADDED) {
                    if (!_state._equivalence->Copied(expected->origin, *authored)) {
                        return false;
                    }
                } else if (!Related(*expected, *authored)) {
                    return false;
                }
            }
            return true;
        }

    private:
        const CompositionState &_state;
        std::map<std::uint32_t, std::set<ObjectIdentity>> _targets;
        std::map<ObjectIdentity, std::uint32_t> _copyOrigins;
        std::set<ObjectIdentity> _possibleCopies;
        std::set<ObjectIdentity> _unresolvedCopies;
    };

    bool Transparent(const PortableValue &original, const PortableValue &replacement) const {
        const bool containsAdded =
            std::any_of(replacement.relocations.begin(), replacement.relocations.end(), [](const auto &site) {
                const auto identity = std::get_if<ObjectIdentity>(&site.target);
                return identity && identity->kind == ObjectIdentity::Kind::ADDED;
            });
        return containsAdded && _equivalence->Equal(original, replacement);
    }

    static std::optional<std::uint32_t> Origin(const ObjectIdentity &identity) {
        return identity.kind == ObjectIdentity::Kind::VANILLA || identity.kind == ObjectIdentity::Kind::FORK
                   ? std::optional(identity.origin)
                   : std::nullopt;
    }

    ObjectIdentity Allocate(const ObjectIdentity &authored, const ObjectIdentity &seed,
                            std::optional<std::uint32_t> origin) {
        if (_nextInstance == UINT32_MAX) {
            throw std::runtime_error("NDF physical instance limit exceeded");
        }
        const auto instance = ObjectIdentity::Instance(_nextInstance++);
        _instances.emplace(instance, Instance{authored, seed, origin});
        if (_output.explicitProvenance) {
            ObjectIdentity semantic;
            if (authored.kind == ObjectIdentity::Kind::ADDED) {
                semantic = authored;
            } else {
                const auto source = _output.provenance.find(seed);
                if (source == _output.provenance.end()) {
                    throw std::runtime_error("NDF allocated instance has no explicit source provenance");
                }
                const auto owner = _definitionOwners.find(authored);
                const auto contributor = authored.kind == ObjectIdentity::Kind::FORK && owner != _definitionOwners.end()
                                             ? owner->second
                                         : source->second.owner.empty() ? std::string{"pristine"}
                                                                        : source->second.owner;
                semantic =
                    StageIdentity::Derived(contributor, authored.kind == ObjectIdentity::Kind::FORK ? "fork" : "alias",
                                           authored, source->second);
            }
            _output.provenance.emplace(instance, std::move(semantic));
        }
        return instance;
    }

    ObjectIdentity Seed(const ObjectIdentity &instance) const {
        const auto found = _instances.find(instance);
        return found == _instances.end() || !found->second.origin ? instance : found->second.seed;
    }

    ObjectIdentity Alias(std::uint32_t origin, const ObjectIdentity &seed) const {
        const auto found = _aliases.find({origin, seed});
        return found == _aliases.end() ? seed : found->second;
    }

    ObjectIdentity EnsureAlias(std::uint32_t origin, const ObjectIdentity &seed) {
        if (_deleted.contains(origin)) {
            throw std::runtime_error("Conflicting authored changes: source owner has been deleted");
        }
        const auto key = std::make_pair(origin, seed);
        const auto found = _aliases.find(key);
        if (found != _aliases.end()) {
            return found->second;
        }
        const auto owners = _identities.Origins(seed);
        if (owners.size() <= 1) {
            _aliases.emplace(key, seed);
            return seed;
        }
        const auto current = _output.objects.find(seed);
        if (current == _output.objects.end()) {
            throw std::runtime_error("Conflicting authored changes: shared effective seed no longer exists");
        }
        const auto instance = Allocate(ObjectIdentity::Vanilla(origin), seed, origin);
        _aliases.emplace(key, instance);
        _output.objects.emplace(instance, current->second);
        if (const auto fields = _authoredFields.find(seed); fields != _authoredFields.end()) {
            _authoredFields[instance] = fields->second;
        }
        InheritReferenceHistory(seed, instance);
        _pendingAliases.push_back(key);
        return instance;
    }

    std::vector<ObjectIdentity> CurrentOwners(std::uint32_t origin, const ObjectIdentity &seed) const {
        std::vector<ObjectIdentity> result{Alias(origin, seed)};
        const auto forks = _originSeedForks.find({origin, seed});
        if (forks != _originSeedForks.end()) {
            result.insert(result.end(), forks->second.begin(), forks->second.end());
        }
        return result;
    }

    ObjectIdentity Fork(const ObjectIdentity &authored, const ObjectIdentity &current) {
        if (authored.kind != ObjectIdentity::Kind::FORK || !_definitions.contains(authored)) {
            throw std::runtime_error("Unresolved identity: scoped reference has no authored object definition");
        }
        if (_deleted.contains(authored.origin)) {
            throw std::runtime_error("Conflicting authored changes: scoped seed owner was deleted");
        }
        if (!Related(ObjectIdentity::Vanilla(authored.origin), current)) {
            throw std::runtime_error("Contradictory identity: selected scoped seed has a different logical owner");
        }
        const auto currentInfo = _instances.find(current);
        if (currentInfo != _instances.end() && currentInfo->second.authored == authored) {
            return current;
        }
        const auto seed = Seed(current);
        auto &instances = _forks[authored];
        if (const auto found = instances.find(current); found != instances.end()) {
            return found->second;
        }
        const auto source = _output.objects.find(current);
        if (source == _output.objects.end()) {
            throw std::runtime_error("Conflicting authored changes: scoped seed was deleted");
        }
        const auto instance = Allocate(authored, seed, authored.origin);
        instances.emplace(current, instance);
        _originForks[authored.origin].insert(instance);
        _originSeedForks[{authored.origin, seed}].insert(instance);
        _output.objects.emplace(instance, source->second);
        InheritReferenceHistory(current, instance);
        _inheritedFrom.emplace(instance, current);
        _newForks.push_back({authored, instance});
        return instance;
    }

    ObjectIdentity CopyInstance(const ObjectIdentity &authored, std::uint32_t origin, const ObjectIdentity &current) {
        if (_deleted.contains(origin)) {
            throw std::runtime_error("Conflicting authored changes: exact-copy seed owner was deleted");
        }
        if (!Related(ObjectIdentity::Vanilla(origin), current)) {
            throw std::runtime_error("Contradictory identity: exact-copy occurrence has a different logical owner");
        }
        const auto key = std::make_tuple(authored, origin, current);
        if (const auto found = _copies.find(key); found != _copies.end()) {
            return found->second;
        }
        const auto source = _output.objects.find(current);
        if (source == _output.objects.end()) {
            throw std::runtime_error("Conflicting authored changes: exact-copy seed was deleted");
        }
        const auto seed = Seed(current);
        const auto instance = Allocate(authored, seed, origin);
        _copies.emplace(key, instance);
        _originForks[origin].insert(instance);
        _originSeedForks[{origin, seed}].insert(instance);
        _output.objects.emplace(instance, source->second);
        InheritReferenceHistory(current, instance);
        _inheritedFrom.emplace(instance, current);
        _newForks.push_back({authored, instance, true});
        return instance;
    }

    static PortableValue::Relocation *Relocation(PortableValue &value, std::uint32_t offset) {
        const auto found = std::lower_bound(value.relocations.begin(), value.relocations.end(), offset,
                                            [](const auto &entry, auto target) { return entry.offset < target; });
        return found != value.relocations.end() && found->offset == offset ? &*found : nullptr;
    }

    static const PortableValue::Relocation *Relocation(const PortableValue &value, std::uint32_t offset) {
        const auto found = std::lower_bound(value.relocations.begin(), value.relocations.end(), offset,
                                            [](const auto &entry, auto target) { return entry.offset < target; });
        return found != value.relocations.end() && found->offset == offset ? &*found : nullptr;
    }

    using ReferenceRanges = std::map<std::uint64_t, std::uint64_t>;
    struct ReferenceReplacement {
        std::uint64_t pristineOffset;
        std::uint32_t pristineType;
        std::size_t pristineLength;
        PortableValue value;
    };
    struct AuthoredReference {
        std::optional<std::uint32_t> origin;
        std::uint32_t offset;
        std::shared_ptr<const ReferenceReplacement> replacement;
    };
    using LogicalReferenceTargets = std::map<std::uint64_t, AuthoredReference>;
    struct ReferenceHistoryField {
        ReferenceRanges ranges;
        LogicalReferenceTargets targets;
    };
    using ReferenceHistory = std::map<LayerDelta::Property, ReferenceHistoryField>;

    void InheritReferenceHistory(const ObjectIdentity &source, const ObjectIdentity &instance) {
        const auto history = _referenceHistory.find(source);
        if (history == _referenceHistory.end()) {
            _referenceHistory.erase(instance);
        } else {
            _referenceHistory[instance] = history->second;
        }
    }

    static bool Overlaps(const ReferenceRanges &ranges, std::uint64_t start, std::uint64_t end) {
        const auto after = ranges.lower_bound(start);
        if (after != ranges.end() && after->first < end) {
            return true;
        }
        return after != ranges.begin() && std::prev(after)->second > start;
    }

    bool ReferenceRangeBlocked(const ObjectIdentity &instance, const LayerDelta::Property &property,
                               std::uint64_t start, std::uint64_t end) const {
        const auto history = _referenceHistory.find(instance);
        if (history == _referenceHistory.end()) {
            return false;
        }
        const auto field = history->second->find(property);
        return field != history->second->end() && Overlaps(field->second.ranges, start, end);
    }

    void RecordReferenceReplacement(const ObjectIdentity &instance, const LayerDelta::Property &property,
                                    std::uint32_t rootOffset, const PortableValue *original,
                                    const LogicalReferenceTargets &targets, const PortableValue &value) {
        if (!original || std::none_of(original->relocations.begin(), original->relocations.end(), [](const auto &site) {
                return std::holds_alternative<ObjectIdentity>(site.target);
            })) {
            return;
        }
        std::uint64_t start = rootOffset, end = start + original->bytes.size();
        auto &history = _referenceHistory[instance];
        if (!history) {
            history = std::make_shared<ReferenceHistory>();
        } else if (history.use_count() != 1) {
            history = std::make_shared<ReferenceHistory>(*history);
        }
        auto &field = (*history)[property];
        auto replaced = field.targets.lower_bound(start);
        while (replaced != field.targets.end() && replaced->first < end) {
            replaced = field.targets.erase(replaced);
        }
        std::shared_ptr<const ReferenceReplacement> replacement;
        if (!targets.empty()) {
            replacement = std::make_shared<ReferenceReplacement>(
                ReferenceReplacement{rootOffset, original->type, original->bytes.size(), value});
        }
        for (const auto &[offset, target] : targets) {
            field.targets.emplace(static_cast<std::uint64_t>(rootOffset) + offset,
                                  AuthoredReference{target.origin, target.offset, replacement});
        }
        auto next = field.ranges.lower_bound(start);
        if (next != field.ranges.begin() && std::prev(next)->second >= start) {
            --next;
        }
        while (next != field.ranges.end() && next->first <= end) {
            start = (std::min)(start, next->first);
            end = (std::max)(end, next->second);
            next = field.ranges.erase(next);
        }
        field.ranges.emplace_hint(next, start, end);
        MarkChanged(instance, property);
    }

    static PortableValue Subvalue(const ValueStructure &structure, std::size_t node) {
        PortableValue value;
        const auto &entry = structure.At(node);
        value.type = entry.type;
        const auto bytes = structure.Bytes(node);
        value.bytes.assign(bytes.begin(), bytes.end());
        for (auto relocation : structure.Relocations(node)) {
            relocation.offset -= static_cast<std::uint32_t>(entry.offset);
            value.relocations.push_back(std::move(relocation));
        }
        return value;
    }

    void ReplayAuthoredOccurrences(ValueCorrespondence::Matches &matches, const PortableValue &original,
                                   const PortableValue *current, const ObjectIdentity &instance,
                                   const LayerDelta::Property &property, std::uint32_t rootOffset) const {
        const auto history = _referenceHistory.find(instance);
        if (history == _referenceHistory.end()) {
            return;
        }
        const auto field = history->second->find(property);
        if (field == history->second->end()) {
            return;
        }
        std::optional<ValueStructure> before, now;
        std::map<std::size_t, std::optional<std::size_t>> positions;
        std::set<std::size_t> expanded;
        std::map<const ReferenceReplacement *, std::optional<std::size_t>> replacements;
        auto nodeAt = [](const ValueStructure &structure, std::uint32_t offset) {
            const auto site = Relocation(structure.Value(), offset);
            return site
                       ? structure.RelocationNode(static_cast<std::size_t>(site - structure.Value().relocations.data()))
                       : ValueStructure::NONE;
        };
        auto expandMap = [&](std::size_t parent, std::size_t counterpart) {
            if (!expanded.insert(parent).second) {
                return;
            }
            if (before->At(parent).type != 0x12 || now->At(counterpart).type != 0x12) {
                return;
            }
            ValueReferenceResolver::MapEntries pristineKeys, currentKeys;
            std::vector<std::size_t> pristineValues, currentValues;
            auto keys = [&](const ValueStructure &structure, std::size_t root,
                            ValueReferenceResolver::MapEntries &entries, std::vector<std::size_t> &values) {
                for (auto key = structure.At(root).firstChild; key != ValueStructure::NONE;) {
                    const auto value = structure.At(key).nextSibling;
                    if (value == ValueStructure::NONE) {
                        throw std::runtime_error("Authored map provenance has no value role");
                    }
                    entries.emplace_back(Subvalue(structure, key), PortableValue{});
                    values.push_back(value);
                    key = structure.At(value).nextSibling;
                }
            };
            keys(*before, parent, pristineKeys, pristineValues);
            keys(*now, counterpart, currentKeys, currentValues);
            const auto normalized = ReconcileKeys(pristineKeys, currentKeys);
            std::map<PortableValue, std::optional<std::size_t>> index;
            for (std::size_t item = 0; item < normalized.size(); ++item) {
                const auto [entry, added] = index.emplace(normalized[item], currentValues[item]);
                if (!added) {
                    entry->second.reset();
                }
            }
            for (std::size_t item = 0; item < pristineKeys.size(); ++item) {
                const auto found = index.find(NormalizeKey(pristineKeys[item].first, true));
                positions.emplace(pristineValues[item], found == index.end() ? std::nullopt : found->second);
            }
        };
        auto locate = [&](const ReferenceReplacement &replacement,
                          std::uint32_t originalOffset) -> std::optional<std::size_t> {
            const auto known = replacements.find(&replacement);
            if (known != replacements.end()) {
                return known->second;
            }
            std::optional<std::size_t> result;
            if (current && replacement.pristineOffset >= rootOffset) {
                if (!before) {
                    before.emplace(original);
                    now.emplace(*current);
                    positions.emplace(0, 0);
                }
                const auto relative = replacement.pristineOffset - rootOffset;
                auto source = nodeAt(*before, originalOffset);
                for (unsigned depth = 0; depth < 128 && source != ValueStructure::NONE; ++depth) {
                    const auto &entry = before->At(source);
                    if (entry.offset == relative && entry.type == replacement.pristineType &&
                        entry.length == replacement.pristineLength) {
                        break;
                    }
                    source = entry.parent;
                }
                if (source != ValueStructure::NONE) {
                    std::vector<std::size_t> path;
                    for (auto ancestor = source; ancestor != ValueStructure::NONE && !positions.contains(ancestor);
                         ancestor = before->At(ancestor).parent) {
                        path.push_back(ancestor);
                    }
                    while (!path.empty()) {
                        const auto child = path.back();
                        path.pop_back();
                        const auto parent = before->At(child).parent;
                        const auto position = positions.find(parent);
                        if (position != positions.end() && position->second) {
                            expandMap(parent, *position->second);
                        }
                        if (!positions.contains(child)) {
                            positions.emplace(child, std::nullopt);
                        }
                    }
                    const auto position = positions.find(source);
                    if (position != positions.end() && position->second) {
                        const ValueStructure recorded(replacement.value);
                        if (SameInheritedSubtree(*now, *position->second, recorded, 0)) {
                            result = position->second;
                        }
                    }
                }
            }
            replacements.emplace(&replacement, result);
            return result;
        };
        for (auto &[offset, match] : matches) {
            const auto absolute = static_cast<std::uint64_t>(rootOffset) + offset;
            if (!Overlaps(field->second.ranges, absolute, absolute + 1)) {
                continue;
            }
            const auto site = Relocation(original, offset);
            const auto expected = site ? std::get_if<ObjectIdentity>(&site->target) : nullptr;
            const auto authored = field->second.targets.find(absolute);
            const bool known = expected && authored != field->second.targets.end();
            const bool retained = known && authored->second.origin == Origin(*expected);
            if (retained && authored->second.replacement) {
                const auto container = locate(*authored->second.replacement, offset);
                if (container) {
                    const auto selected = now->At(*container).offset + authored->second.offset;
                    const auto actual =
                        selected <= UINT32_MAX ? Relocation(*current, static_cast<std::uint32_t>(selected)) : nullptr;
                    const auto target = actual ? std::get_if<ObjectIdentity>(&actual->target) : nullptr;
                    if (target && Related(*expected, *target)) {
                        match.status = ReferenceStatus::MATCHED;
                        match.effectiveOffset = static_cast<std::uint32_t>(selected);
                        match.evidence = ReferenceEvidenceKind::IDENTITY;
                        match.context.clear();
                        match.candidates.clear();
                        match.candidateCount = 0;
                        continue;
                    }
                }
            }
            if (match.effectiveOffset) {
                match.candidates = {*match.effectiveOffset};
                match.candidateCount = 1;
            }
            match.status = known && !retained ? ReferenceStatus::CONTRADICTORY : ReferenceStatus::UNRESOLVED;
            match.effectiveOffset.reset();
            match.context =
                known && !retained
                    ? "Conflicting authored changes: a prior atomic replacement changed the pristine logical target"
                    : "Conflicting authored changes: current reference no longer has a verifiable authored occurrence";
        }
        std::map<std::uint32_t, std::uint32_t> claims;
        for (auto &[offset, match] : matches) {
            if (match.status != ReferenceStatus::MATCHED || !match.effectiveOffset) {
                continue;
            }
            const auto [claim, added] = claims.emplace(*match.effectiveOffset, offset);
            if (!added) {
                auto &previous = matches.at(claim->second);
                previous.status = match.status = ReferenceStatus::AMBIGUOUS;
                previous.effectiveOffset.reset();
                match.effectiveOffset.reset();
                previous.context = match.context =
                    "Conflicting authored changes: independent pristine occurrences claim one authored reference";
            }
        }
    }

    bool SameInheritedSubtree(const ValueStructure &current, std::size_t currentNode, const ValueStructure &baseline,
                              std::size_t baselineNode) const {
        if (current.At(currentNode).type != baseline.At(baselineNode).type) {
            return false;
        }
        const auto currentBytes = current.Bytes(currentNode), baselineBytes = baseline.Bytes(baselineNode);
        if (currentBytes.size() != baselineBytes.size() ||
            !std::equal(currentBytes.begin(), currentBytes.end(), baselineBytes.begin())) {
            return false;
        }
        const auto currentReferences = current.Relocations(currentNode),
                   baselineReferences = baseline.Relocations(baselineNode);
        if (currentReferences.size() != baselineReferences.size()) {
            return false;
        }
        const auto currentOffset = current.At(currentNode).offset, baselineOffset = baseline.At(baselineNode).offset;
        for (std::size_t index = 0; index < currentReferences.size(); ++index) {
            const auto &left = currentReferences[index], &right = baselineReferences[index];
            if (left.offset - currentOffset != right.offset - baselineOffset ||
                left.target.index() != right.target.index()) {
                return false;
            }
            if (const auto target = std::get_if<ObjectIdentity>(&left.target)) {
                if (Seed(*target) != Seed(std::get<ObjectIdentity>(right.target))) {
                    return false;
                }
            } else if (left.target != right.target) {
                return false;
            }
        }
        return true;
    }

    ValueCorrespondence::Matches MatchOccurrences(const PortableValue &original, const PortableValue *current,
                                                  const ObjectIdentity &authored, const ObjectIdentity &instance,
                                                  const LayerDelta::Property &property,
                                                  std::uint32_t rootOffset) const {
        auto matches = ValueCorrespondence::Match(original, current, *this);
        ReplayAuthoredOccurrences(matches, original, current, instance, property, rootOffset);
        const auto origin = Origin(authored);
        if (!current || !origin || std::none_of(matches.begin(), matches.end(), [](const auto &entry) {
                return entry.second.status == ReferenceStatus::UNRESOLVED ||
                       entry.second.status == ReferenceStatus::AMBIGUOUS;
            })) {
            return matches;
        }
        const auto initial = Initial(instance);
        if (!initial) {
            return matches;
        }
        const auto field = initial->properties.find(property);
        if (field == initial->properties.end()) {
            return matches;
        }

        const ValueStructure before(original), now(*current), baseline(field->second);
        struct Alignment {
            std::size_t current = ValueStructure::NONE;
            std::size_t baseline = ValueStructure::NONE;
            bool contradictory = false;
            bool checked = false;
            bool intact = false;
        };
        std::map<std::size_t, Alignment> alignments;
        std::set<std::uint32_t> claimed;
        auto node = [&](const ValueStructure &structure, std::uint32_t offset) {
            const auto site = Relocation(structure.Value(), offset);
            return site
                       ? structure.RelocationNode(static_cast<std::size_t>(site - structure.Value().relocations.data()))
                       : ValueStructure::NONE;
        };
        for (const auto &[offset, match] : matches) {
            if (match.status != ReferenceStatus::MATCHED || !match.effectiveOffset) {
                continue;
            }
            claimed.insert(*match.effectiveOffset);
            if (offset > UINT32_MAX - rootOffset) {
                continue;
            }
            const auto &cached = _identities.ResolveOccurrence(*origin, Seed(instance), property, rootOffset + offset);
            if (cached.status != ReferenceStatus::MATCHED || !cached.effectiveOffset) {
                continue;
            }
            auto first = node(before, offset), second = node(now, *match.effectiveOffset);
            auto third = node(baseline, *cached.effectiveOffset);
            for (unsigned depth = 0; depth < 128 && first != ValueStructure::NONE && second != ValueStructure::NONE &&
                                     third != ValueStructure::NONE;
                 ++depth) {
                const auto &a = before.At(first), &b = now.At(second), &c = baseline.At(third);
                if (a.type != b.type || a.type != c.type ||
                    (a.parent != ValueStructure::NONE && (a.role != b.role || a.role != c.role))) {
                    break;
                }
                auto &alignment = alignments[first];
                if (alignment.current == ValueStructure::NONE) {
                    alignment.current = second;
                    alignment.baseline = third;
                } else if (alignment.current != second || alignment.baseline != third) {
                    alignment.contradictory = true;
                }
                first = a.parent;
                second = b.parent;
                third = c.parent;
            }
        }
        for (auto &[offset, match] : matches) {
            if ((match.status != ReferenceStatus::UNRESOLVED && match.status != ReferenceStatus::AMBIGUOUS) ||
                offset > UINT32_MAX - rootOffset) {
                continue;
            }
            const auto &cached = _identities.ResolveOccurrence(*origin, Seed(instance), property, rootOffset + offset);
            if (cached.status != ReferenceStatus::MATCHED || !cached.effectiveOffset) {
                continue;
            }
            auto ancestor = node(before, offset);
            if (ancestor == ValueStructure::NONE) {
                continue;
            }
            ancestor = before.At(ancestor).parent;
            for (unsigned depth = 0; depth < 128 && ancestor != ValueStructure::NONE;
                 ++depth, ancestor = before.At(ancestor).parent) {
                const auto found = alignments.find(ancestor);
                if (found == alignments.end() || found->second.contradictory) {
                    continue;
                }
                auto &alignment = found->second;
                if (!alignment.checked) {
                    const auto &scope = before.At(ancestor);
                    const auto start = static_cast<std::uint64_t>(rootOffset) + scope.offset;
                    alignment.checked = true;
                    alignment.intact = !ReferenceRangeBlocked(instance, property, start, start + scope.length) &&
                                       SameInheritedSubtree(now, alignment.current, baseline, alignment.baseline);
                }
                if (!alignment.intact) {
                    continue;
                }
                const auto &from = baseline.At(alignment.baseline), &to = now.At(alignment.current);
                if (*cached.effectiveOffset < from.offset || *cached.effectiveOffset >= from.offset + from.length) {
                    continue;
                }
                const auto selected = to.offset + (*cached.effectiveOffset - from.offset);
                if (selected > UINT32_MAX || claimed.contains(static_cast<std::uint32_t>(selected))) {
                    continue;
                }
                const auto pristineSite = Relocation(original, offset);
                const auto currentSite = Relocation(*current, static_cast<std::uint32_t>(selected));
                const auto expected = pristineSite ? std::get_if<ObjectIdentity>(&pristineSite->target) : nullptr;
                const auto target = currentSite ? std::get_if<ObjectIdentity>(&currentSite->target) : nullptr;
                if (!expected || !target || !Related(*expected, *target)) {
                    continue;
                }
                match = cached;
                match.pristineOffset = offset;
                match.effectiveOffset = static_cast<std::uint32_t>(selected);
                match.context.clear();
                match.candidates.clear();
                match.candidateCount = 0;
                claimed.insert(*match.effectiveOffset);
                break;
            }
        }
        return matches;
    }

    std::string IdentityFailure(std::uint32_t origin) const {
        std::string result =
            std::string(ReferenceStatusName(_identities.Status(origin))) + ": " + _identities.Describe(origin);
        result += "; plausible=";
        for (const auto &candidate : _identities.Plausible(origin)) {
            result += " [" + _identities.Describe(candidate, false) + "]";
        }
        return result;
    }

    std::string Conflict(const OccurrenceMatch *match, const PortableValue &original, const PortableValue *current,
                         std::uint32_t offset, std::uint32_t rootOffset) const {
        std::string result;
        const auto status = match ? match->status : ReferenceStatus::UNRESOLVED;
        switch (status) {
        case ReferenceStatus::REMOVED:
            result = "Genuine removal";
            break;
        case ReferenceStatus::AMBIGUOUS:
            result = "Ambiguous occurrence";
            break;
        case ReferenceStatus::INCOMPATIBLE:
            result = "Incompatible class";
            break;
        case ReferenceStatus::CONTRADICTORY:
            result = "Contradictory identity";
            break;
        default:
            result = "Unresolved identity";
            break;
        }
        result += ": pristine-offset=" + std::to_string(static_cast<std::uint64_t>(rootOffset) + offset) +
                  " context=" + ValueCorrespondence::Describe(original, offset);
        if (const auto site = Relocation(original, offset)) {
            if (const auto identity = std::get_if<ObjectIdentity>(&site->target)) {
                result += " expected=" + Describe(identity->origin);
            }
        }
        if (match) {
            result += " evidence=" + std::string(ReferenceEvidenceName(match->evidence)) +
                      " candidates=" + std::to_string(match->candidateCount);
            for (const auto candidate : match->candidates) {
                result += " [offset=" + std::to_string(candidate);
                if (current) {
                    const auto site = Relocation(*current, candidate);
                    if (const auto identity = site ? std::get_if<ObjectIdentity>(&site->target) : nullptr) {
                        result += " instance=" + InstanceName(*identity) +
                                  " class=" + std::string(ClassName(*identity, false));
                    }
                }
                result += "]";
            }
            if (!match->context.empty()) {
                result += " reason=" + match->context;
            }
        }
        return result;
    }

    std::map<std::uint32_t, OccurrenceMatch>
    ResolveRewire(const PortableValue *current, const PortableValue &original,
                  const std::map<std::uint32_t, ObjectIdentity> &changes, const ObjectIdentity &authored,
                  const ObjectIdentity &instance, const LayerDelta::Property &property, std::uint32_t rootOffset) {
        const auto matches = MatchOccurrences(original, current, authored, instance, property, rootOffset);
        std::vector<std::string> errors;
        for (const auto &[offset, target] : changes) {
            const auto before = Relocation(original, offset);
            if (target.kind != ObjectIdentity::Kind::FORK || !before ||
                before->target != PortableValue::Target(ObjectIdentity::Vanilla(target.origin))) {
                errors.push_back("Invalid authored provenance: scoped reference does not match pristine-offset=" +
                                 std::to_string(static_cast<std::uint64_t>(rootOffset) + offset));
                continue;
            }
            const auto match = matches.find(offset);
            if (match == matches.end() || match->second.status != ReferenceStatus::MATCHED ||
                !match->second.effectiveOffset) {
                auto detail =
                    Conflict(match == matches.end() ? nullptr : &match->second, original, current, offset, rootOffset);
                if (Origin(authored) && offset <= UINT32_MAX - rootOffset) {
                    const auto &initial =
                        _identities.ResolveOccurrence(*Origin(authored), Seed(instance), property, rootOffset + offset);
                    if (initial.status == ReferenceStatus::MATCHED) {
                        detail = "Conflicting authored changes: current occurrence differs from established effective "
                                 "baseline; " +
                                 detail;
                    }
                }
                errors.push_back(std::move(detail));
                continue;
            }
            const auto site = current ? Relocation(*current, *match->second.effectiveOffset) : nullptr;
            const auto identity = site ? std::get_if<ObjectIdentity>(&site->target) : nullptr;
            if (!identity || !Related(ObjectIdentity::Vanilla(target.origin), *identity)) {
                errors.push_back("Contradictory identity: matched occurrence does not retain " +
                                 Describe(target.origin));
            }
        }
        if (!errors.empty()) {
            throw CompositionConflict(std::move(errors));
        }
        return matches;
    }

    void Rewire(PortableValue &current, const PortableValue &original,
                const std::map<std::uint32_t, ObjectIdentity> &changes, const ObjectIdentity &authored,
                const ObjectIdentity &instance, const LayerDelta::Property &property, std::uint32_t rootOffset) {
        const auto matches = ResolveRewire(&current, original, changes, authored, instance, property, rootOffset);
        for (const auto &[offset, target] : changes) {
            auto *site = Relocation(current, *matches.at(offset).effectiveOffset);
            auto &identity = std::get<ObjectIdentity>(site->target);
            identity = Fork(target, identity);
        }
    }

    void Replace(PortableValue &value, const PortableValue *original, const PortableValue *current,
                 const ObjectIdentity &authored, const ObjectIdentity &instance, const LayerDelta::Property &property,
                 std::uint32_t rootOffset) {
        std::map<std::uint32_t, std::uint32_t> sourceOffsets;
        std::map<std::uint32_t, std::vector<std::uint32_t>> originalOccurrences;
        LogicalReferenceTargets authoredTargets;
        std::map<std::uint32_t, OccurrenceMatch> currentMatches;
        std::unique_ptr<AuthoringEvidence> evidence;
        if (original) {
            evidence = std::make_unique<AuthoringEvidence>(*this, *original, value);
            const auto authoredMatches = ValueCorrespondence::Match(*original, &value, *evidence);
            for (const auto &site : original->relocations) {
                if (const auto target = std::get_if<ObjectIdentity>(&site.target)) {
                    if (const auto origin = Origin(*target)) {
                        originalOccurrences[*origin].push_back(site.offset);
                    }
                }
            }
            for (const auto &[offset, match] : authoredMatches) {
                if (match.status == ReferenceStatus::MATCHED && match.effectiveOffset) {
                    sourceOffsets.emplace(*match.effectiveOffset, offset);
                    const auto site = Relocation(value, *match.effectiveOffset);
                    if (const auto target = site ? std::get_if<ObjectIdentity>(&site->target) : nullptr) {
                        auto origin = Origin(*target);
                        const auto before = Relocation(*original, offset);
                        const auto expected = before ? std::get_if<ObjectIdentity>(&before->target) : nullptr;
                        if (!origin && expected && target->kind == ObjectIdentity::Kind::ADDED &&
                            _equivalence->Copied(expected->origin, *target)) {
                            origin = expected->origin;
                        }
                        authoredTargets.emplace(offset, AuthoredReference{origin, *match.effectiveOffset, {}});
                    }
                }
            }
            currentMatches = MatchOccurrences(*original, current, authored, instance, property, rootOffset);
        }
        auto occurrenceTarget = [&](std::uint32_t origin, std::uint32_t offset) -> std::optional<ObjectIdentity> {
            const auto expected = ObjectIdentity::Vanilla(origin);
            const auto match = currentMatches.find(offset);
            if (current && match != currentMatches.end() && match->second.status == ReferenceStatus::MATCHED &&
                match->second.effectiveOffset) {
                const auto site = Relocation(*current, *match->second.effectiveOffset);
                const auto target = site ? std::get_if<ObjectIdentity>(&site->target) : nullptr;
                if (target && Related(expected, *target)) {
                    return *target;
                }
            }
            const auto sourceOrigin = Origin(authored);
            if (!sourceOrigin) {
                return std::nullopt;
            }
            if (offset > UINT32_MAX - rootOffset) {
                throw std::runtime_error("NDF pristine occurrence offset overflow");
            }
            const auto &initial =
                _identities.ResolveOccurrence(*sourceOrigin, Seed(instance), property, rootOffset + offset);
            if (initial.status != ReferenceStatus::MATCHED || !initial.effectiveOffset) {
                return std::nullopt;
            }
            const auto object = _effective.objects.find(Seed(instance));
            if (object == _effective.objects.end()) {
                return std::nullopt;
            }
            const auto field = object->second.properties.find(property);
            const auto site = field == object->second.properties.end()
                                  ? nullptr
                                  : Relocation(field->second, *initial.effectiveOffset);
            const auto target = site ? std::get_if<ObjectIdentity>(&site->target) : nullptr;
            return target && Related(expected, *target) ? std::optional(Alias(origin, *target)) : std::nullopt;
        };
        std::vector<std::string> errors;
        for (auto &relocation : value.relocations) {
            auto identity = std::get_if<ObjectIdentity>(&relocation.target);
            if (!identity) {
                continue;
            }
            const auto requested = *identity;
            auto origin = Origin(requested);
            bool copied = false;
            try {
                const auto source = sourceOffsets.find(relocation.offset);
                std::optional<std::uint32_t> occurrence;
                if (original && source != sourceOffsets.end()) {
                    const auto before = Relocation(*original, source->second);
                    const auto expected = before ? std::get_if<ObjectIdentity>(&before->target) : nullptr;
                    if (expected && origin && Origin(*expected) == origin) {
                        occurrence = source->second;
                    } else if (expected && requested.kind == ObjectIdentity::Kind::ADDED &&
                               _equivalence->Copied(expected->origin, requested)) {
                        origin = expected->origin;
                        occurrence = source->second;
                        copied = true;
                    }
                }
                if (!origin && source == sourceOffsets.end() && evidence &&
                    evidence->RequiresCopyOccurrence(requested)) {
                    origin = evidence->CopyOrigin(requested);
                    if (!origin) {
                        throw std::runtime_error(
                            "Ambiguous occurrence: exact Added copy has no unique authored collection role");
                    }
                    copied = true;
                }
                std::optional<ObjectIdentity> selected;
                if (origin && occurrence) {
                    selected = occurrenceTarget(*origin, *occurrence);
                    if (!selected) {
                        const auto found = currentMatches.find(*occurrence);
                        const auto status =
                            found == currentMatches.end() ? ReferenceStatus::UNRESOLVED : found->second.status;
                        throw std::runtime_error(std::string(ReferenceStatusName(status)) +
                                                 ": required inherited reference has no proven current or initial "
                                                 "owner at pristine-offset=" +
                                                 std::to_string(rootOffset + *occurrence));
                    }
                } else if (origin && originalOccurrences.contains(*origin)) {
                    for (const auto offset : originalOccurrences.at(*origin)) {
                        const auto candidate = occurrenceTarget(*origin, offset);
                        if (!candidate || (selected && *selected != *candidate)) {
                            throw std::runtime_error(
                                "Ambiguous occurrence: inherited target cannot be bound to one proven effective "
                                "instance; global correspondence cannot replace missing ownership evidence");
                        }
                        selected = *candidate;
                    }
                }
                if (!selected) {
                    *identity = Resolve(requested);
                } else if (copied) {
                    *identity = CopyInstance(requested, *origin, *selected);
                } else if (requested.kind == ObjectIdentity::Kind::FORK) {
                    *identity = Fork(requested, *selected);
                } else {
                    if (_deleted.contains(*origin)) {
                        throw std::runtime_error(
                            "Conflicting authored changes: replacement references a deleted owner");
                    }
                    *identity = *selected;
                }
            } catch (const std::exception &error) {
                errors.push_back("authored-offset=" + std::to_string(relocation.offset) +
                                 " pristine-container-offset=" + std::to_string(rootOffset) + " expected=" +
                                 (origin ? Describe(*origin) : InstanceName(requested)) + " reason=" + error.what());
            }
        }
        if (!errors.empty()) {
            throw CompositionConflict(std::move(errors));
        }
        RecordReferenceReplacement(instance, property, rootOffset, original, authoredTargets, value);
    }

    std::vector<ObjectIdentity> KeyOrigins(const ObjectIdentity &identity) const {
        const auto instance = _instances.find(identity);
        if (instance != _instances.end()) {
            if (instance->second.authored.kind == ObjectIdentity::Kind::FORK || !instance->second.origin) {
                return {instance->second.authored};
            }
            return {ObjectIdentity::Vanilla(*instance->second.origin)};
        }
        std::vector<ObjectIdentity> result;
        for (const auto origin : _identities.Origins(identity)) {
            result.push_back(ObjectIdentity::Vanilla(origin));
        }
        return result;
    }

    static PortableValue KeyPattern(const PortableValue &key) {
        auto pattern = key;
        for (auto &relocation : pattern.relocations) {
            if (auto identity = std::get_if<ObjectIdentity>(&relocation.target)) {
                *identity = ObjectIdentity::Vanilla(0);
            }
        }
        return pattern;
    }

    std::vector<PortableValue> ReconcileKeys(const ValueReferenceResolver::MapEntries &pristine,
                                             const ValueReferenceResolver::MapEntries &current) const {
        auto references = [](const auto &entries) {
            for (const auto &[key, value] : entries) {
                for (const auto &relocation : key.relocations) {
                    if (std::holds_alternative<ObjectIdentity>(relocation.target)) {
                        return true;
                    }
                }
            }
            return false;
        };
        if (!references(pristine) && !references(current)) {
            std::vector<PortableValue> result;
            result.reserve(current.size());
            for (const auto &[key, value] : current) {
                result.push_back(key);
            }
            return result;
        }
        struct Group {
            std::vector<std::size_t> members;
            std::map<std::pair<std::uint32_t, ObjectIdentity>, std::vector<std::size_t>> anchors;
        };
        std::map<PortableValue, Group> groups;
        for (std::size_t index = 0; index < pristine.size(); ++index) {
            const auto &key = pristine[index].first;
            auto &group = groups[KeyPattern(key)];
            group.members.push_back(index);
            for (const auto &relocation : key.relocations) {
                if (const auto identity = std::get_if<ObjectIdentity>(&relocation.target)) {
                    group.anchors[{relocation.offset, *identity}].push_back(index);
                }
            }
        }
        std::vector<PortableValue> result;
        result.reserve(current.size());
        std::vector<std::string> errors;
        for (std::size_t index = 0; index < current.size(); ++index) {
            try {
                const auto &key = current[index].first;
                const auto group = groups.find(KeyPattern(key));
                if (group == groups.end()) {
                    result.push_back(NormalizeKey(key, false));
                    continue;
                }
                std::map<std::uint32_t, std::vector<ObjectIdentity>> relations;
                std::vector<const std::vector<std::size_t> *> candidates;
                std::size_t smallest = (std::numeric_limits<std::size_t>::max)();
                for (const auto &relocation : key.relocations) {
                    const auto identity = std::get_if<ObjectIdentity>(&relocation.target);
                    if (!identity) {
                        continue;
                    }
                    auto origins = KeyOrigins(*identity);
                    std::vector<const std::vector<std::size_t> *> selected;
                    std::size_t count = 0;
                    for (const auto &origin : origins) {
                        const auto found = group->second.anchors.find({relocation.offset, origin});
                        if (found == group->second.anchors.end()) {
                            continue;
                        }
                        selected.push_back(&found->second);
                        count += found->second.size();
                    }
                    relations.emplace(relocation.offset, std::move(origins));
                    if (count < smallest) {
                        smallest = count;
                        candidates = std::move(selected);
                    }
                }
                if (relations.empty()) {
                    candidates.push_back(&group->second.members);
                }
                std::optional<std::size_t> matched;
                for (const auto bucket : candidates) {
                    for (const auto candidate : *bucket) {
                        const auto &before = pristine[candidate].first;
                        bool equal = true;
                        for (const auto &relocation : before.relocations) {
                            const auto identity = std::get_if<ObjectIdentity>(&relocation.target);
                            if (!identity) {
                                continue;
                            }
                            const auto allowed = relations.find(relocation.offset);
                            if (allowed == relations.end() || std::find(allowed->second.begin(), allowed->second.end(),
                                                                        *identity) == allowed->second.end()) {
                                equal = false;
                                break;
                            }
                        }
                        if (!equal) {
                            continue;
                        }
                        if (matched && *matched != candidate) {
                            std::string detail = "Ambiguous occurrence: current map key[" + std::to_string(index) +
                                                 "] matches pristine key[" + std::to_string(*matched) + "] and key[" +
                                                 std::to_string(candidate) +
                                                 "] through deduplicated object correspondence";
                            for (const auto selected : {*matched, candidate}) {
                                for (const auto &relocation : pristine[selected].first.relocations) {
                                    if (const auto identity = std::get_if<ObjectIdentity>(&relocation.target)) {
                                        detail += " [" + _identities.Describe(*identity, true) + "]";
                                    }
                                }
                            }
                            throw std::runtime_error(detail);
                        }
                        matched = candidate;
                    }
                }
                result.push_back(matched ? NormalizeKey(pristine[*matched].first, true) : NormalizeKey(key, false));
            } catch (const std::exception &error) {
                errors.push_back("map-key[" + std::to_string(index) + "] " + error.what());
            }
        }
        if (!errors.empty()) {
            throw CompositionConflict(std::move(errors));
        }
        return result;
    }

    PortableValue NormalizeKey(const PortableValue &value, bool authored) const {
        auto result = value;
        for (auto &relocation : result.relocations) {
            auto identity = std::get_if<ObjectIdentity>(&relocation.target);
            if (!identity) {
                continue;
            }
            std::optional<std::uint32_t> origin;
            if (authored && identity->kind == ObjectIdentity::Kind::FORK) {
                relocation.target = std::string("scoped-object:") + InstanceName(*identity);
                continue;
            }
            if (!authored) {
                const auto info = _instances.find(*identity);
                if (info != _instances.end() && info->second.authored.kind == ObjectIdentity::Kind::FORK) {
                    relocation.target = std::string("scoped-object:") + InstanceName(info->second.authored);
                    continue;
                }
            }
            if (authored) {
                origin = Origin(*identity);
            } else {
                const auto instance = _instances.find(*identity);
                if (instance != _instances.end()) {
                    origin = instance->second.origin;
                } else {
                    const auto owners = _identities.Origins(*identity);
                    if (owners.size() == 1) {
                        origin = owners.front();
                    }
                }
            }
            if (origin) {
                relocation.target = std::string("pristine-object:") + std::to_string(*origin);
            } else if (!authored) {
                const auto instance = _instances.find(*identity);
                relocation.target = std::string("authored-object:") +
                                    InstanceName(instance == _instances.end() ? *identity : instance->second.authored);
            } else {
                relocation.target = std::string("authored-object:") + InstanceName(*identity);
            }
        }
        return result;
    }

    std::map<ObjectIdentity, std::string> _definitionOwners;
    const Document &_pristine;
    const Document &_effective;
    const BaselineIdentity &_identities;
    Document &_output;
    std::uint32_t _nextInstance = 0;
    AuthoredEquivalence::Definitions _definitions;
    std::unique_ptr<AuthoredEquivalence> _equivalence;
    std::map<std::uint32_t, std::string> _exports;
    std::map<std::uint32_t, std::vector<PortableValue::Name>> _exportPaths;
    std::map<ObjectIdentity, std::size_t> _rootOwners;
    std::map<ObjectIdentity, std::set<LayerDelta::Property>> _authoredFields;
    std::map<ObjectIdentity, std::shared_ptr<ReferenceHistory>> _referenceHistory;
    std::map<ObjectIdentity, ObjectIdentity> _inheritedFrom;
    std::map<ObjectIdentity, Instance> _instances;
    std::map<ObjectIdentity, ObjectIdentity> _added;
    std::map<std::pair<std::uint32_t, ObjectIdentity>, ObjectIdentity> _aliases;
    std::map<ObjectIdentity, std::map<ObjectIdentity, ObjectIdentity>> _forks;
    std::map<std::tuple<ObjectIdentity, std::uint32_t, ObjectIdentity>, ObjectIdentity> _copies;
    std::map<std::uint32_t, std::set<ObjectIdentity>> _originForks;
    std::map<std::pair<std::uint32_t, ObjectIdentity>, std::set<ObjectIdentity>> _originSeedForks;
    std::set<std::uint32_t> _deleted;
    std::deque<std::pair<std::uint32_t, ObjectIdentity>> _pendingAliases;
    std::deque<Binding> _newForks;
};

}
