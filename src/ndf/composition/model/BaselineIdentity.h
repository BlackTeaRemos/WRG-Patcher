#pragma once

#include "IdentityEvidence.h"
#include "ReferenceEvidence.h"
#include "ValueCorrespondence.h"
#include "ValueTokens.h"
#include "../wire/ByteWriter.h"
#include <deque>
#include <limits>
#include <unordered_set>

namespace wrg::ndf::composition {

class BaselineIdentity final : public ReferenceEvidence {
public:
    struct IncomingOccurrence {
        std::uint32_t sourceOrigin;
        ObjectIdentity sourceInstance;
        LayerDelta::Property property;
        std::uint32_t pristineOffset;
        std::uint32_t effectiveOffset;
    };

    struct Metrics {
        std::size_t objectPairs = 0;
        std::size_t propertyMatches = 0;
        std::size_t processedProperties = 0;
        std::size_t matchedOccurrences = 0;
        std::size_t exactGraphPairs = 0;
    };

    static void Separate(Document &effective) {
        auto objects = std::move(effective.objects);
        while (!objects.empty()) {
            auto object = objects.extract(objects.begin());
            object.key() = Physical(object.key());
            bool references = false;
            for (const auto &[property, value] : object.mapped().properties) {
                references |= HasReferences(value);
            }
            if (references) {
                object.mapped().properties.EditValues([](PortableValue &value) {
                    for (auto &relocation : value.relocations) {
                        if (auto *target = std::get_if<ObjectIdentity>(&relocation.target)) {
                            *target = Physical(*target);
                        }
                    }
                });
            }
            if (!effective.objects.insert(std::move(object)).inserted) {
                throw std::runtime_error("Duplicate effective NDF physical instance");
            }
        }
        for (auto &[name, target] : effective.exports) {
            target = Physical(target);
        }
        Topology topology;
        for (const auto &target : effective.topology) {
            topology.insert(Physical(target));
        }
        effective.topology = std::move(topology);
    }

    BaselineIdentity(const Document &pristine, const Document &effective)
        : _pristine(pristine), _effective(effective), _evidence(pristine, effective) {
        IndexReferences(pristine, true);
        IndexReferences(effective, false);
        for (const auto &[origin, instance] : _evidence.Anchors()) {
            Add(origin, instance, Evidence::EXPLICIT);
        }
        IndexRoots();
        Propagate();
        ProveExactGraphs();
        Propagate();
        Finalize();
    }

    const Document &Pristine() const { return _pristine; }
    const Document &Effective() const { return _effective; }
    const Metrics &Statistics() const { return _metrics; }

    const std::vector<ObjectIdentity> &Candidates(std::uint32_t origin) const {
        static const std::vector<ObjectIdentity> empty;
        const auto found = _forward.find(origin);
        if (found == _forward.end()) {
            return empty;
        }
        auto [view, created] = _candidateViews.try_emplace(origin);
        if (created) {
            view->second.reserve(found->second.size());
            for (const auto instance : found->second) {
                view->second.push_back(ObjectIdentity::Baseline(instance));
            }
        }
        return view->second;
    }

    const std::vector<std::uint32_t> &Origins(const ObjectIdentity &instance) const {
        static const std::vector<std::uint32_t> empty;
        if (instance.kind != ObjectIdentity::Kind::BASELINE) {
            return empty;
        }
        const auto found = _reverse.find(instance.origin);
        return found == _reverse.end() ? empty : found->second;
    }

    bool Related(const ObjectIdentity &pristine, const ObjectIdentity &effective) const override {
        return pristine.kind == ObjectIdentity::Kind::VANILLA && effective.kind == ObjectIdentity::Kind::BASELINE &&
               _relations.contains(Pack(pristine.origin, effective.origin));
    }

    bool Compatible(const ObjectIdentity &pristine, const ObjectIdentity &effective) const override {
        return _evidence.Compatible(pristine, effective);
    }

    std::string_view ClassName(const ObjectIdentity &identity, bool pristine) const override {
        return _evidence.ClassName(identity, pristine);
    }

    std::optional<std::string> IdentityKey(const ObjectIdentity &identity, bool pristine) const override {
        return _evidence.IdentityKey(identity, pristine);
    }

    std::size_t Shape(const ObjectIdentity &identity, bool pristine) const override {
        return _evidence.Shape(identity, pristine);
    }

    bool EqualShape(const ObjectIdentity &pristine, const ObjectIdentity &effective) const override {
        return _evidence.EqualShape(pristine, effective);
    }

    void RelatedTargets(const ObjectIdentity &pristine, std::vector<ObjectIdentity> &output) const override {
        if (pristine.kind != ObjectIdentity::Kind::VANILLA) {
            return;
        }
        if (const auto found = _forward.find(pristine.origin); found != _forward.end()) {
            output.reserve(output.size() + found->second.size());
            for (const auto instance : found->second) {
                output.push_back(ObjectIdentity::Baseline(instance));
            }
        }
    }

    void Descendants(const ObjectIdentity &identity, bool pristine,
                     std::vector<ReferenceDescendant> &output) const override {
        if (identity.kind != (pristine ? ObjectIdentity::Kind::VANILLA : ObjectIdentity::Kind::BASELINE)) {
            return;
        }
        auto &cache = pristine ? _pristineDescendants : _effectiveDescendants;
        auto [entry, created] = cache.try_emplace(identity.origin);
        if (created) {
            const auto &document = pristine ? _pristine : _effective;
            const auto object = document.objects.find(identity);
            if (object == document.objects.end()) {
                return;
            }
            for (const auto &[property, value] : object->second.properties) {
                if (!HasReferences(value)) {
                    continue;
                }
                std::string prefix;
                ValueTokens::Text(prefix, property.first);
                ValueTokens::Text(prefix, property.second);
                if (value.type == 0x09) {
                    if (const auto *relocation = ValueStructure::DirectReference(value)) {
                        entry->second.push_back({std::get<ObjectIdentity>(relocation->target), prefix});
                    }
                    continue;
                }
                const ValueStructure structure(value);
                ValueTokens tokens(structure, *this, pristine);
                for (std::size_t index = 0; index < value.relocations.size(); ++index) {
                    if (const auto *target = std::get_if<ObjectIdentity>(&value.relocations[index].target)) {
                        std::string role = prefix;
                        ValueTokens::Text(role, tokens.Role(structure.RelocationNode(index), 0));
                        entry->second.push_back({*target, std::move(role)});
                    }
                }
            }
        }
        output.insert(output.end(), entry->second.begin(), entry->second.end());
    }

    bool ProveLocalRoles(const PortableValue &before, const PortableValue &after,
                         std::span<const ReferenceOccurrencePair> occurrences) const override {
        if (occurrences.empty()) {
            return false;
        }
        const auto firstOwner = _valueOwners.find(&before);
        const auto secondOwner = _valueOwners.find(&after);
        if (firstOwner == _valueOwners.end() || secondOwner == _valueOwners.end() || !firstOwner->second.pristine ||
            secondOwner->second.pristine || *firstOwner->second.property != *secondOwner->second.property ||
            !Related(ObjectIdentity::Vanilla(firstOwner->second.source),
                     ObjectIdentity::Baseline(secondOwner->second.source))) {
            return false;
        }
        std::unordered_set<std::uint32_t> originalOffsets, currentOffsets;
        std::unordered_set<Pair> checked;
        for (const auto &occurrence : occurrences) {
            const auto *origin = Target(&before, occurrence.pristineOffset);
            const auto *instance = Target(&after, occurrence.effectiveOffset);
            if (!origin || !instance || !Compatible(*origin, *instance) ||
                !originalOffsets.insert(occurrence.pristineOffset).second ||
                !currentOffsets.insert(occurrence.effectiveOffset).second) {
                return false;
            }
            const auto pair = Pack(origin->origin, instance->origin);
            if (!checked.insert(pair).second) {
                continue;
            }
            const auto &local = LocalProof(pair);
            if (!local.equal) {
                return false;
            }
            for (const auto child : local.children) {
                if (!Compatible(ObjectIdentity::Vanilla(Origin(child)), ObjectIdentity::Baseline(Instance(child)))) {
                    return false;
                }
            }
        }
        return true;
    }

    bool ProveUnchangedRegion(const PortableValue &before, const PortableValue &after,
                              std::span<const ReferenceOccurrencePair> occurrences,
                              bool interchangeable) const override {
        if (occurrences.empty()) {
            return false;
        }
        const auto firstOwner = _valueOwners.find(&before);
        const auto secondOwner = _valueOwners.find(&after);
        if (firstOwner == _valueOwners.end() || secondOwner == _valueOwners.end() || !firstOwner->second.pristine ||
            secondOwner->second.pristine || *firstOwner->second.property != *secondOwner->second.property ||
            !Related(ObjectIdentity::Vanilla(firstOwner->second.source),
                     ObjectIdentity::Baseline(secondOwner->second.source))) {
            return false;
        }
        std::unordered_set<std::uint32_t> originalOffsets, currentOffsets, origins, instances;
        std::unordered_set<Pair> visited;
        std::deque<Pair> pending;
        auto append = [&](const ObjectIdentity &origin, const ObjectIdentity &instance) {
            if (!Compatible(origin, instance)) {
                return false;
            }
            if (Related(origin, instance)) {
                return !interchangeable ||
                       (_forward.at(origin.origin).size() == 1 && _reverse.at(instance.origin).size() == 1);
            }
            if (_forward.contains(origin.origin) || _reverse.contains(instance.origin)) {
                return false;
            }
            const auto pair = Pack(origin.origin, instance.origin);
            if (visited.insert(pair).second) {
                origins.insert(origin.origin);
                instances.insert(instance.origin);
                pending.push_back(pair);
            }
            return true;
        };
        for (const auto &occurrence : occurrences) {
            const auto *origin = Target(&before, occurrence.pristineOffset);
            const auto *instance = Target(&after, occurrence.effectiveOffset);
            if (!origin || !instance || !append(*origin, *instance)) {
                return false;
            }
            originalOffsets.insert(occurrence.pristineOffset);
            currentOffsets.insert(occurrence.effectiveOffset);
        }
        while (!pending.empty()) {
            const auto pair = pending.front();
            pending.pop_front();
            const auto &local = LocalProof(pair);
            if (!local.equal) {
                return false;
            }
            for (const auto child : local.children) {
                if (!append(ObjectIdentity::Vanilla(Origin(child)), ObjectIdentity::Baseline(Instance(child)))) {
                    return false;
                }
            }
        }
        if (!interchangeable) {
            return true;
        }
        auto closed = [&](const auto &nodes, const auto &incoming, const auto &offsets, const ValueOwner &owner,
                          const Document &document, bool pristine) {
            for (const auto node : nodes) {
                const auto id = pristine ? ObjectIdentity::Vanilla(node) : ObjectIdentity::Baseline(node);
                const auto *record = _evidence.Find(id, pristine);
                if (!record || !record->keys.empty() || document.topology.contains(id)) {
                    return false;
                }
                if (const auto found = incoming.find(node); found != incoming.end()) {
                    for (const auto &site : found->second) {
                        if (nodes.contains(site.source)) {
                            continue;
                        }
                        if (site.source != owner.source || *site.property != *owner.property ||
                            !offsets.contains(site.offset)) {
                            return false;
                        }
                    }
                }
            }
            return true;
        };
        return closed(origins, _pristineIncoming, originalOffsets, firstOwner->second, _pristine, true) &&
               closed(instances, _effectiveIncoming, currentOffsets, secondOwner->second, _effective, false);
    }

    const OccurrenceMatch &ResolveOccurrence(std::uint32_t origin, const ObjectIdentity &effectiveSource,
                                             const LayerDelta::Property &property, std::uint32_t pristineOffset) const {
        static const OccurrenceMatch unresolved;
        if (!Related(ObjectIdentity::Vanilla(origin), effectiveSource)) {
            return unresolved;
        }
        const auto source = _pristine.objects.find(ObjectIdentity::Vanilla(origin));
        if (source == _pristine.objects.end()) {
            return unresolved;
        }
        const auto field = source->second.properties.find(property);
        if (field == source->second.properties.end()) {
            return unresolved;
        }
        const auto found = _taskIndex.find({Pack(origin, effectiveSource.origin), &field->first});
        if (found == _taskIndex.end()) {
            return unresolved;
        }
        const auto &matches = _tasks[found->second].matches;
        const auto match = matches.find(pristineOffset);
        return match == matches.end() ? unresolved : match->second;
    }

    const std::vector<IncomingOccurrence> &Incoming(std::uint32_t origin, const ObjectIdentity &effectiveTarget) const {
        static const std::vector<IncomingOccurrence> empty;
        if (effectiveTarget.kind != ObjectIdentity::Kind::BASELINE) {
            return empty;
        }
        const auto key = Pack(origin, effectiveTarget.origin);
        const auto found = _incoming.find(key);
        if (found == _incoming.end()) {
            return empty;
        }
        auto [view, created] = _incomingViews.try_emplace(key);
        if (created) {
            view->second.reserve(found->second.size());
            for (const auto &site : found->second) {
                const auto &task = _tasks[site.task];
                view->second.push_back({Origin(task.pair), ObjectIdentity::Baseline(Instance(task.pair)),
                                        *task.property, site.pristineOffset, site.effectiveOffset});
            }
        }
        return view->second;
    }

    ReferenceStatus Status(std::uint32_t origin) const {
        const auto found = _statuses.find(origin);
        if (found != _statuses.end()) {
            return found->second;
        }
        const auto status = ResolveStatus(origin);
        _statuses.emplace(origin, status);
        return status;
    }

    std::string Describe(const ObjectIdentity &identity, bool pristine) const {
        return _evidence.Describe(identity, pristine);
    }

    std::string Describe(std::uint32_t origin) const {
        std::ostringstream text;
        text << _evidence.Describe(ObjectIdentity::Vanilla(origin), true)
             << "; status=" << ReferenceStatusName(Status(origin));
        const auto found = _forward.find(origin);
        if (found != _forward.end()) {
            text << "; counterparts=" << found->second.size();
            for (std::size_t index = 0; index < (std::min)(found->second.size(), std::size_t{8}); ++index) {
                const auto instance = found->second[index];
                text << " [" << instance << " " << EvidenceName(_relations.at(Pack(origin, instance))) << "]";
            }
        }
        return text.str();
    }

    std::vector<ObjectIdentity> Plausible(std::uint32_t origin, std::size_t limit = 8) const {
        std::vector<ObjectIdentity> result;
        const auto &explicitCandidates = _evidence.ExplicitCandidates(origin);
        const auto &candidates = explicitCandidates.empty() ? _evidence.ClassCandidates(origin) : explicitCandidates;
        for (const auto instance : candidates) {
            if (result.size() == limit) {
                break;
            }
            result.push_back(ObjectIdentity::Baseline(instance));
        }
        return result;
    }

private:
    using Property = LayerDelta::Property;
    using Field = PropertyValues::Values::value_type;
    using Pair = std::uint64_t;
    enum class Evidence : std::uint8_t { EXPLICIT, OWNERSHIP, DESCENDANT, TOPOLOGY, EXACT_GRAPH };

    struct TaskKey {
        Pair pair;
        const Property *property;
        bool operator==(const TaskKey &) const = default;
    };

    struct TaskHash {
        std::size_t operator()(const TaskKey &key) const noexcept {
            const auto first = std::hash<Pair>{}(key.pair);
            const auto second = std::hash<const Property *>{}(key.property);
            return first ^ (second + 0x9e3779b9u + (first << 6) + (first >> 2));
        }
    };

    struct Task {
        Pair pair = 0;
        const Property *property = nullptr;
        const PortableValue *before = nullptr;
        const PortableValue *after = nullptr;
        std::map<std::uint32_t, OccurrenceMatch> matches;
        bool probe = false;
        bool queued = false;
        bool unresolved = true;
        bool watched = false;
    };

    struct PristineSite {
        std::uint32_t source;
        const Property *property;
        std::uint32_t offset;
    };

    struct ValueOwner {
        std::uint32_t source;
        const Property *property;
        bool pristine;
    };

    struct ExactLocalProof {
        bool equal = false;
        std::vector<Pair> children;
    };

    struct Site {
        std::uint32_t task;
        std::uint32_t pristineOffset;
        std::uint32_t effectiveOffset;
    };

    struct Role {
        std::string_view sourceClass;
        const Property *property;
        std::string_view occurrence;

        bool operator<(const Role &other) const {
            if (sourceClass != other.sourceClass) {
                return sourceClass < other.sourceClass;
            }
            if (*property != *other.property) {
                return *property < *other.property;
            }
            return occurrence < other.occurrence;
        }
    };

    struct Owner {
        std::uint32_t source = 0;
        const Field *field = nullptr;
        bool multiple = false;
    };

    using Ownership = std::map<Role, Owner>;
    using OwnershipIndex = std::unordered_map<std::uint32_t, Ownership>;

    static Pair Pack(std::uint32_t origin, std::uint32_t instance) {
        return (static_cast<Pair>(origin) << 32) | instance;
    }

    static std::uint32_t Origin(Pair pair) { return static_cast<std::uint32_t>(pair >> 32); }
    static std::uint32_t Instance(Pair pair) { return static_cast<std::uint32_t>(pair); }

    static ObjectIdentity Physical(const ObjectIdentity &identity) {
        if (identity.kind != ObjectIdentity::Kind::VANILLA) {
            throw std::runtime_error("Effective NDF separation requires native object slots");
        }
        return ObjectIdentity::Baseline(identity.origin);
    }

    static bool HasReferences(const PortableValue &value) {
        return std::any_of(value.relocations.begin(), value.relocations.end(), [](const auto &relocation) {
            return std::holds_alternative<ObjectIdentity>(relocation.target);
        });
    }

    static const ObjectIdentity *Target(const PortableValue *value, std::uint32_t offset) {
        if (!value) {
            return nullptr;
        }
        const auto found =
            std::lower_bound(value->relocations.begin(), value->relocations.end(), offset,
                             [](const auto &relocation, auto position) { return relocation.offset < position; });
        return found != value->relocations.end() && found->offset == offset
                   ? std::get_if<ObjectIdentity>(&found->target)
                   : nullptr;
    }

    static std::string_view EvidenceName(Evidence evidence) {
        switch (evidence) {
        case Evidence::EXPLICIT:
            return "explicit identity";
        case Evidence::OWNERSHIP:
            return "identified owner occurrence";
        case Evidence::DESCENDANT:
            return "identified descendant ownership";
        case Evidence::TOPOLOGY:
            return "root membership";
        case Evidence::EXACT_GRAPH:
            return "unique exact graph";
        }
        return "unknown";
    }

    const ExactLocalProof &LocalProof(Pair pair) const {
        auto [entry, created] = _localProofs.try_emplace(pair);
        if (!created) {
            return entry->second;
        }
        const auto origin = ObjectIdentity::Vanilla(Origin(pair));
        const auto instance = ObjectIdentity::Baseline(Instance(pair));
        auto &proof = entry->second;
        proof.equal = Shape(origin, true) == Shape(instance, false) && EqualShape(origin, instance);
        if (!proof.equal) {
            return proof;
        }
        const auto &before = _pristine.objects.at(origin);
        const auto &after = _effective.objects.at(instance);
        for (const auto &[property, value] : before.properties) {
            const auto &current = after.properties.at(property);
            for (std::size_t index = 0; index < value.relocations.size(); ++index) {
                if (const auto *target = std::get_if<ObjectIdentity>(&value.relocations[index].target)) {
                    proof.children.push_back(
                        Pack(target->origin, std::get<ObjectIdentity>(current.relocations[index].target).origin));
                }
            }
        }
        return proof;
    }

    void IndexReferences(const Document &document, bool pristine) {
        auto &ownership = pristine ? _pristineOwnership : _effectiveOwnership;
        auto &incoming = pristine ? _pristineIncoming : _effectiveIncoming;
        ownership.reserve(document.objects.size());
        incoming.reserve(document.objects.size());
        for (const auto &[source, object] : document.objects) {
            for (const auto &field : object.properties) {
                if (!HasReferences(field.second)) {
                    continue;
                }
                _valueOwners.emplace(&field.second, ValueOwner{source.origin, &field.first, pristine});
                auto record = [&](const PortableValue::Relocation &relocation, std::string_view role) {
                    const auto &target = std::get<ObjectIdentity>(relocation.target);
                    incoming[target.origin].push_back({source.origin, &field.first, relocation.offset});
                    auto &roles = ownership[target.origin];
                    const auto [entry, created] = roles.try_emplace(Role{object.className, &field.first, role},
                                                                    Owner{source.origin, &field, false});
                    if (!created && entry->second.source != source.origin) {
                        entry->second.multiple = true;
                    }
                };
                if (field.second.type == 0x09) {
                    if (const auto *relocation = ValueStructure::DirectReference(field.second)) {
                        record(*relocation, {});
                    }
                } else {
                    const ValueStructure structure(field.second);
                    ValueTokens tokens(structure, *this, pristine);
                    for (std::size_t index = 0; index < field.second.relocations.size(); ++index) {
                        const auto &relocation = field.second.relocations[index];
                        if (!std::holds_alternative<ObjectIdentity>(relocation.target)) {
                            continue;
                        }
                        const auto &role = *_roles.emplace(tokens.Role(structure.RelocationNode(index), 0)).first;
                        record(relocation, role);
                    }
                }
                if (pristine) {
                    _fields[source.origin].push_back(&field);
                }
            }
        }
    }

    static PortableValue Roots(const Document &document, std::unordered_map<std::uint32_t, std::uint32_t> *offsets) {
        PortableValue value;
        value.type = 0x11;
        ByteWriter bytes;
        bytes.Word(ByteWriter::Size(document.topology.size()));
        for (const auto &identity : document.topology) {
            bytes.Word(0x09);
            bytes.Word(0xbbbbbbbb);
            const auto offset = ByteWriter::Size(bytes.Position());
            bytes.Word(0);
            bytes.Word(0);
            value.relocations.push_back({offset, identity});
            if (offsets) {
                offsets->emplace(identity.origin, offset);
            }
        }
        value.bytes = std::move(bytes).Finish();
        return value;
    }

    void IndexRoots() {
        if (_pristine.topology.empty()) {
            return;
        }
        _pristineRoots = Roots(_pristine, &_rootOffsets);
        _effectiveRoots = Roots(_effective, nullptr);
        _rootTask = ByteWriter::Size(_tasks.size());
        Task task;
        task.before = &_pristineRoots;
        task.after = &_effectiveRoots;
        _tasks.push_back(std::move(task));
        Queue(*_rootTask);
    }

    bool Add(std::uint32_t origin, std::uint32_t instance, Evidence evidence) {
        if (!Compatible(ObjectIdentity::Vanilla(origin), ObjectIdentity::Baseline(instance))) {
            return false;
        }
        const auto pair = Pack(origin, instance);
        if (!_relations.emplace(pair, evidence).second) {
            return false;
        }
        _forward[origin].push_back(instance);
        _reverse[instance].push_back(origin);
        _pairs.push_back(pair);
        ++_metrics.objectPairs;
        Signal(_pristineWatchers, origin);
        Signal(_effectiveWatchers, instance);
        SignalOwners(_pristineWatchers, _pristineIncoming, origin);
        SignalOwners(_effectiveWatchers, _effectiveIncoming, instance);
        return true;
    }

    void Queue(std::uint32_t index) {
        auto &task = _tasks[index];
        if (!task.queued) {
            task.queued = true;
            _pending.push_back(index);
        }
    }

    void Signal(const std::unordered_map<std::uint32_t, std::vector<std::uint32_t>> &watchers, std::uint32_t identity) {
        const auto found = watchers.find(identity);
        if (found == watchers.end()) {
            return;
        }
        for (const auto task : found->second) {
            if (_tasks[task].unresolved) {
                Queue(task);
            }
        }
    }

    void SignalOwners(const std::unordered_map<std::uint32_t, std::vector<std::uint32_t>> &watchers,
                      const std::unordered_map<std::uint32_t, std::vector<PristineSite>> &incoming,
                      std::uint32_t target) {
        if (const auto found = incoming.find(target); found != incoming.end()) {
            std::optional<std::uint32_t> previous;
            for (const auto &site : found->second) {
                if (!previous || *previous != site.source) {
                    Signal(watchers, site.source);
                    previous = site.source;
                }
            }
        }
    }

    void Watch(std::uint32_t index) {
        auto &task = _tasks[index];
        if (task.watched) {
            return;
        }
        task.watched = true;
        auto add = [&](const PortableValue *value, auto &watchers) {
            if (!value) {
                return;
            }
            std::unordered_set<std::uint32_t> unique;
            for (const auto &relocation : value->relocations) {
                const auto *target = std::get_if<ObjectIdentity>(&relocation.target);
                if (target && unique.insert(target->origin).second) {
                    watchers[target->origin].push_back(index);
                }
            }
        };
        add(task.before, _pristineWatchers);
        add(task.after, _effectiveWatchers);
    }

    void AddTask(std::uint32_t origin, std::uint32_t instance, const Field &field, bool probe) {
        const TaskKey key{Pack(origin, instance), &field.first};
        if (const auto found = _taskIndex.find(key); found != _taskIndex.end()) {
            auto &task = _tasks[found->second];
            if (task.probe && !probe) {
                task.probe = false;
                Queue(found->second);
            }
            return;
        }
        const auto &object = _effective.objects.at(ObjectIdentity::Baseline(instance));
        const auto after = object.properties.find(field.first);
        Task task;
        task.pair = key.pair;
        task.property = &field.first;
        task.before = &field.second;
        task.after = after == object.properties.end() ? nullptr : &after->second;
        task.probe = probe;
        const auto index = ByteWriter::Size(_tasks.size());
        _tasks.push_back(std::move(task));
        _taskIndex.emplace(key, index);
        ++_metrics.propertyMatches;
        Queue(index);
    }

    void ExpandParents(Pair pair) {
        const auto before = _pristineOwnership.find(Origin(pair));
        const auto after = _effectiveOwnership.find(Instance(pair));
        if (before == _pristineOwnership.end() || after == _effectiveOwnership.end()) {
            return;
        }
        const auto &left = before->second;
        const auto &right = after->second;
        auto probe = [&](const Owner &original, const Owner &effective) {
            if (original.multiple || effective.multiple ||
                _relations.contains(Pack(original.source, effective.source)) ||
                !Compatible(ObjectIdentity::Vanilla(original.source), ObjectIdentity::Baseline(effective.source))) {
                return;
            }
            AddTask(original.source, effective.source, *original.field, true);
        };
        if (left.size() <= right.size()) {
            for (const auto &[role, original] : left) {
                if (const auto found = right.find(role); found != right.end()) {
                    probe(original, found->second);
                }
            }
        } else {
            for (const auto &[role, effective] : right) {
                if (const auto found = left.find(role); found != left.end()) {
                    probe(found->second, effective);
                }
            }
        }
    }

    void Propagate() {
        while (!_pairs.empty() || !_pending.empty()) {
            while (!_pairs.empty()) {
                const auto pair = _pairs.front();
                _pairs.pop_front();
                if (const auto fields = _fields.find(Origin(pair)); fields != _fields.end()) {
                    for (const auto *field : fields->second) {
                        AddTask(Origin(pair), Instance(pair), *field, false);
                    }
                }
                ExpandParents(pair);
            }
            if (!_pending.empty()) {
                const auto index = _pending.front();
                _pending.pop_front();
                _tasks[index].queued = false;
                Process(index);
            }
        }
    }

    void Process(std::uint32_t index) {
        auto &task = _tasks[index];
        ++_metrics.processedProperties;
        auto matches = ValueCorrespondence::Match(*task.before, task.after, *this);
        if (task.probe) {
            bool identified = false;
            for (const auto &[offset, match] : matches) {
                if (match.status != ReferenceStatus::MATCHED || !match.effectiveOffset) {
                    continue;
                }
                const auto *before = Target(task.before, offset);
                const auto *after = Target(task.after, *match.effectiveOffset);
                identified |= before && after && Related(*before, *after);
            }
            if (!identified) {
                task.matches = std::move(matches);
                task.unresolved = true;
                Watch(index);
                return;
            }
            if (!Add(Origin(task.pair), Instance(task.pair), Evidence::DESCENDANT) && !_relations.contains(task.pair)) {
                task.unresolved = false;
                return;
            }
            task.probe = false;
        }
        for (auto &[offset, match] : matches) {
            const auto previous = task.matches.find(offset);
            if (previous != task.matches.end() && previous->second.status == ReferenceStatus::MATCHED) {
                if (match.status == ReferenceStatus::MATCHED &&
                    match.effectiveOffset != previous->second.effectiveOffset) {
                    match.status = ReferenceStatus::CONTRADICTORY;
                    match.effectiveOffset.reset();
                    match.context = "Established reference occurrence received contradictory correspondence";
                } else {
                    match = previous->second;
                }
            }
        }
        task.matches = std::move(matches);
        task.unresolved = std::any_of(task.matches.begin(), task.matches.end(), [](const auto &entry) {
            return entry.second.status == ReferenceStatus::UNRESOLVED ||
                   entry.second.status == ReferenceStatus::AMBIGUOUS;
        });
        if (task.unresolved) {
            Watch(index);
        }
        for (auto &[offset, match] : task.matches) {
            if (match.status != ReferenceStatus::MATCHED || !match.effectiveOffset) {
                continue;
            }
            const auto *before = Target(task.before, offset);
            const auto *after = Target(task.after, *match.effectiveOffset);
            if (!before || !after || !Compatible(*before, *after)) {
                match.status = ReferenceStatus::CONTRADICTORY;
                match.effectiveOffset.reset();
                continue;
            }
            Add(before->origin, after->origin, task.property ? Evidence::OWNERSHIP : Evidence::TOPOLOGY);
        }
    }

    bool UnclaimedOwners(std::uint32_t origin, std::uint32_t instance) const {
        auto unclaimed = [](std::uint32_t target, const auto &incoming, const auto &identified) {
            const auto found = incoming.find(target);
            return found == incoming.end() ||
                   std::none_of(found->second.begin(), found->second.end(),
                                [&](const auto &site) { return identified.contains(site.source); });
        };
        return unclaimed(origin, _pristineIncoming, _forward) && unclaimed(instance, _effectiveIncoming, _reverse);
    }

    void ProveExactGraphs() {
        std::map<std::uint32_t, std::uint32_t> proposed;
        for (const auto &[origin, instance] : _evidence.ExactCandidates()) {
            if (!_forward.contains(origin) && !_reverse.contains(instance) && UnclaimedOwners(origin, instance)) {
                proposed.emplace(origin, instance);
            }
        }
        std::unordered_map<std::uint32_t, std::vector<std::uint32_t>> dependents;
        std::deque<std::uint32_t> rejected;
        for (const auto &[origin, instance] : proposed) {
            const auto &before = _pristine.objects.at(ObjectIdentity::Vanilla(origin));
            const auto &after = _effective.objects.at(ObjectIdentity::Baseline(instance));
            bool valid = true;
            for (const auto &[property, value] : before.properties) {
                const auto &current = after.properties.at(property);
                for (std::size_t index = 0; index < value.relocations.size(); ++index) {
                    const auto *target = std::get_if<ObjectIdentity>(&value.relocations[index].target);
                    if (!target) {
                        continue;
                    }
                    const auto &counterpart = std::get<ObjectIdentity>(current.relocations[index].target);
                    if (Related(*target, counterpart)) {
                        continue;
                    }
                    const auto candidate = proposed.find(target->origin);
                    if (candidate == proposed.end() || candidate->second != counterpart.origin) {
                        valid = false;
                    } else {
                        dependents[target->origin].push_back(origin);
                    }
                }
            }
            if (!valid) {
                rejected.push_back(origin);
            }
        }
        while (!rejected.empty()) {
            const auto origin = rejected.front();
            rejected.pop_front();
            if (!proposed.erase(origin)) {
                continue;
            }
            if (const auto found = dependents.find(origin); found != dependents.end()) {
                rejected.insert(rejected.end(), found->second.begin(), found->second.end());
            }
        }
        for (const auto &[origin, instance] : proposed) {
            if (Add(origin, instance, Evidence::EXACT_GRAPH)) {
                ++_metrics.exactGraphPairs;
            }
        }
    }

    void Finalize() {
        for (auto &[origin, instances] : _forward) {
            std::sort(instances.begin(), instances.end());
        }
        for (auto &[instance, origins] : _reverse) {
            std::sort(origins.begin(), origins.end());
        }
        for (std::size_t index = 0; index < _tasks.size(); ++index) {
            const auto &task = _tasks[index];
            if (task.probe) {
                continue;
            }
            for (const auto &[offset, match] : task.matches) {
                if (match.status != ReferenceStatus::MATCHED || !match.effectiveOffset) {
                    continue;
                }
                const auto *before = Target(task.before, offset);
                const auto *after = Target(task.after, *match.effectiveOffset);
                if (!before || !after) {
                    continue;
                }
                ++_metrics.matchedOccurrences;
                if (task.property) {
                    _incoming[Pack(before->origin, after->origin)].push_back(
                        {ByteWriter::Size(index), offset, *match.effectiveOffset});
                }
            }
        }
        _valueOwners.clear();
        _valueOwners.rehash(0);
        _effectiveIncoming.clear();
        _effectiveIncoming.rehash(0);
        _pristineDescendants.clear();
        _pristineDescendants.rehash(0);
        _effectiveDescendants.clear();
        _effectiveDescendants.rehash(0);
        _localProofs.clear();
        _localProofs.rehash(0);
        _fields.clear();
        _fields.rehash(0);
        _pristineWatchers.clear();
        _pristineWatchers.rehash(0);
        _effectiveWatchers.clear();
        _effectiveWatchers.rehash(0);
        _pristineOwnership.clear();
        _pristineOwnership.rehash(0);
        _effectiveOwnership.clear();
        _effectiveOwnership.rehash(0);
        _roles.clear();
        _roles.rehash(0);
    }

    ReferenceStatus ResolveStatus(std::uint32_t origin) const {
        const auto *evidence = _evidence.Find(ObjectIdentity::Vanilla(origin), true);
        if (!evidence) {
            return ReferenceStatus::UNRESOLVED;
        }
        if (evidence->contradictory) {
            return ReferenceStatus::CONTRADICTORY;
        }
        if (_forward.contains(origin)) {
            return ReferenceStatus::MATCHED;
        }
        bool observed = false, allRemoved = true, ambiguous = false, contradictory = false, incompatible = false;
        auto observe = [&](ReferenceStatus status) {
            observed = true;
            allRemoved &= status == ReferenceStatus::REMOVED;
            ambiguous |= status == ReferenceStatus::AMBIGUOUS;
            contradictory |= status == ReferenceStatus::CONTRADICTORY;
            incompatible |= status == ReferenceStatus::INCOMPATIBLE;
        };
        if (const auto found = _pristineIncoming.find(origin); found != _pristineIncoming.end()) {
            for (const auto &site : found->second) {
                const auto sources = _forward.find(site.source);
                if (sources == _forward.end()) {
                    observe(ReferenceStatus::UNRESOLVED);
                    continue;
                }
                for (const auto instance : sources->second) {
                    observe(
                        ResolveOccurrence(site.source, ObjectIdentity::Baseline(instance), *site.property, site.offset)
                            .status);
                }
            }
        }
        if (_rootTask) {
            if (const auto found = _rootOffsets.find(origin); found != _rootOffsets.end()) {
                const auto &matches = _tasks[*_rootTask].matches;
                const auto match = matches.find(found->second);
                observe(match == matches.end() ? ReferenceStatus::UNRESOLVED : match->second.status);
            }
        }
        if (contradictory) {
            return ReferenceStatus::CONTRADICTORY;
        }
        if (ambiguous || evidence->duplicate) {
            return ReferenceStatus::AMBIGUOUS;
        }
        if (observed && allRemoved) {
            return ReferenceStatus::REMOVED;
        }
        if (incompatible) {
            return ReferenceStatus::INCOMPATIBLE;
        }
        if (_evidence.ClassCandidates(origin).empty()) {
            return ReferenceStatus::REMOVED;
        }
        return ReferenceStatus::UNRESOLVED;
    }

    const Document &_pristine;
    const Document &_effective;
    IdentityEvidence _evidence;
    std::unordered_map<Pair, Evidence> _relations;
    std::unordered_map<std::uint32_t, std::vector<std::uint32_t>> _forward;
    std::unordered_map<std::uint32_t, std::vector<std::uint32_t>> _reverse;
    std::unordered_map<std::uint32_t, std::vector<const Field *>> _fields;
    std::unordered_map<std::uint32_t, std::vector<PristineSite>> _pristineIncoming;
    std::unordered_map<std::uint32_t, std::vector<PristineSite>> _effectiveIncoming;
    std::unordered_map<const PortableValue *, ValueOwner> _valueOwners;
    mutable std::unordered_map<std::uint32_t, std::vector<ReferenceDescendant>> _pristineDescendants;
    mutable std::unordered_map<std::uint32_t, std::vector<ReferenceDescendant>> _effectiveDescendants;
    mutable std::unordered_map<Pair, ExactLocalProof> _localProofs;
    OwnershipIndex _pristineOwnership;
    OwnershipIndex _effectiveOwnership;
    std::unordered_set<std::string> _roles;
    std::unordered_map<TaskKey, std::uint32_t, TaskHash> _taskIndex;
    std::vector<Task> _tasks;
    std::deque<Pair> _pairs;
    std::deque<std::uint32_t> _pending;
    std::unordered_map<std::uint32_t, std::vector<std::uint32_t>> _pristineWatchers;
    std::unordered_map<std::uint32_t, std::vector<std::uint32_t>> _effectiveWatchers;
    std::unordered_map<Pair, std::vector<Site>> _incoming;
    PortableValue _pristineRoots;
    PortableValue _effectiveRoots;
    std::unordered_map<std::uint32_t, std::uint32_t> _rootOffsets;
    std::optional<std::uint32_t> _rootTask;
    mutable std::unordered_map<std::uint32_t, std::vector<ObjectIdentity>> _candidateViews;
    mutable std::unordered_map<Pair, std::vector<IncomingOccurrence>> _incomingViews;
    mutable std::unordered_map<std::uint32_t, ReferenceStatus> _statuses;
    Metrics _metrics;
};

}
