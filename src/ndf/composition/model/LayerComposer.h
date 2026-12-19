#pragma once

#include "Document.h"
#include "ValueComposer.h"
#include "CompositionState.h"
#include "CompositionConflict.h"
#include <span>

namespace wrg::ndf::composition {

class LayerComposer final {
public:
    static Document Compose(const Document *baseline, const std::optional<LayerDelta::Digest> &digest,
                            std::span<const LayerDelta> layers, const Document *effective = nullptr,
                            const BaselineIdentity *reconciliation = nullptr) {
        ValidateInputs(baseline, digest, layers);
        Document pristine;
        if (!baseline) {
            pristine.native = *layers.front().creation;
            baseline = &pristine;
        }
        if (reconciliation) {
            if (!effective) {
                throw std::runtime_error("NDF reconciliation has no effective document");
            }
            return ComposeEffective(*baseline, *effective, layers, *reconciliation);
        }
        Document output = effective ? *effective : *baseline;
        std::map<std::uint32_t, std::set<ObjectIdentity>> forks;
        for (const auto &layer : layers) {
            for (const auto &change : layer.objects) {
                if (change.first.kind == ObjectIdentity::Kind::FORK) {
                    forks[change.first.origin].insert(change.first);
                }
            }
        }
        for (const auto &layer : layers) {
            ValueComposer::Context context;
            if (effective) {
                CheckBaseline(*baseline, *effective, output, layer, context);
            }
            output.classes.insert(layer.classes.begin(), layer.classes.end());
            output.properties.insert(layer.properties.begin(), layer.properties.end());
            for (const auto &[identity, change] : layer.objects) {
                Object(output, *baseline, layer.modId, identity, change, forks, effective, context);
            }
            for (const auto &[name, target] : layer.exports) {
                auto before = baseline->exports.find(name);
                if (target && (before == baseline->exports.end() || before->second != *target)) {
                    output.exports.insert_or_assign(name, *target);
                } else if (!target && before != baseline->exports.end()) {
                    output.exports.erase(name);
                }
            }
            output.topology.Apply(layer.topology, baseline->topology);
        }
        if (effective) {
            CompleteSchema(output);
        }
        CheckDescriptorIds(effective ? *effective : *baseline, output);
        if (effective) {
            CheckReferences(output);
        }
        return output;
    }

    static Document ComposeDependent(const Document *baseline, const LayerDelta &layer) {
        if (layer.format != 2 || !layer.declaredBaseline || layer.declaredBaseline != layer.admittedBaseline) {
            throw std::runtime_error("Dependent NDF layer has no admitted exact parent stack");
        }
        if (bool(baseline) != bool(layer.baseline) || (baseline && layer.creation) || (!baseline && !layer.creation)) {
            throw std::runtime_error("Dependent NDF creation and parent-stage presence disagree");
        }
        Document empty;
        if (!baseline) {
            empty.native = *layer.creation;
            baseline = &empty;
        }
        Document output = *baseline;
        output.classes.insert(layer.classes.begin(), layer.classes.end());
        output.properties.insert(layer.properties.begin(), layer.properties.end());
        ValueComposer::Context context;
        for (const auto &[identity, change] : layer.objects) {
            const auto inherited = baseline->objects.find(identity);
            const auto *original = inherited == baseline->objects.end() ? nullptr : &inherited->second;
            if (change.deleted) {
                if (!original) {
                    throw std::runtime_error("Dependent NDF deletion has no inherited object identity");
                }
                output.objects.erase(identity);
                continue;
            }
            auto target = output.objects.find(identity);
            if (target == output.objects.end()) {
                if (identity.kind == ObjectIdentity::Kind::ADDED && identity.owner == layer.modId) {
                    target = output.objects.emplace(identity, Document::Object{change.className, {}}).first;
                } else if (identity.kind == ObjectIdentity::Kind::FORK) {
                    const auto source = baseline->objects.find(ObjectIdentity::Vanilla(identity.origin));
                    if (source == baseline->objects.end()) {
                        throw std::runtime_error("Dependent NDF fork has no explicit inherited source");
                    }
                    original = &source->second;
                    target = output.objects.emplace(identity, source->second).first;
                } else {
                    throw std::runtime_error("Dependent NDF layer creates an identity in a foreign namespace");
                }
            }
            Patch(target->second, original, change, context, original);
        }
        for (const auto &[name, target] : layer.exports) {
            if (target) {
                output.exports.insert_or_assign(name, *target);
            } else {
                output.exports.erase(name);
            }
        }
        output.topology.Apply(layer.topology, baseline->topology);
        CompleteSchema(output);
        CheckDescriptorIds(*baseline, output);
        CheckReferences(output);
        return output;
    }

    static void ValidateUnchanged(const Document *baseline, const std::optional<LayerDelta::Digest> &digest,
                                  std::span<const LayerDelta> layers) {
        ValidateInputs(baseline, digest, layers);
        for (const auto &layer : layers) {
            if (!layer.classes.empty() || !layer.properties.empty() || !layer.objects.empty() ||
                !layer.exports.empty() || !layer.topology.empty()) {
                throw std::runtime_error("NDF unchanged validation requires empty layer edits");
            }
        }
    }

private:
    static std::string SourceDescription(const CompositionState &state, const ObjectIdentity &identity,
                                         const LayerDelta::ObjectChange &change) {
        const auto origin = ScopedReferences::Origin(identity);
        return (origin ? state.Describe(*origin) : change.className) +
               " authored=" + CompositionState::InstanceName(identity);
    }

    static void PatchInstance(Document &output, CompositionState &state, const ObjectIdentity &authored,
                              const ObjectIdentity &instance, const LayerDelta::ObjectChange &change,
                              ValueComposer::Context &context, const std::string &layer,
                              std::vector<std::string> &errors) {
        auto prefix = [&]() {
            return "layer=" + layer + " source=" + SourceDescription(state, authored, change) +
                   " instance=" + CompositionState::InstanceName(instance);
        };
        auto found = output.objects.find(instance);
        if (found == output.objects.end()) {
            errors.push_back(prefix() + " reason=Conflicting authored changes: selected instance was deleted");
            return;
        }
        auto &target = found->second;
        const auto original = state.Original(authored);
        const auto initial = state.Initial(instance);
        if (target.className != change.className || (original && original->className != change.className)) {
            errors.push_back(prefix() +
                             " reason=Incompatible class: authored, pristine and effective classes disagree");
            return;
        }
        for (const auto &[property, edit] : change.properties) {
            CompositionState::PropertyResolver references(state, authored, instance, property);
            context.SetReferences(&references);
            try {
                const auto previous = Value(&target, property);
                auto value = ValueComposer::Apply(previous, Value(original, property), edit, 0, &context);
                if (value) {
                    if (!previous || *value != *previous) {
                        target.properties.insert_or_assign(property, std::move(*value),
                                                           initial ? &initial->properties : nullptr);
                        state.MarkChanged(instance, property);
                    }
                } else if (previous) {
                    target.properties.erase(property);
                    state.MarkChanged(instance, property);
                }
            } catch (const CompositionConflict &error) {
                for (const auto &detail : error.Details()) {
                    errors.push_back(prefix() + " property=" + property.first + "." + property.second +
                                     " reason=" + detail);
                }
            } catch (const std::exception &error) {
                errors.push_back(prefix() + " property=" + property.first + "." + property.second +
                                 " reason=" + error.what());
            }
            context.SetReferences(nullptr);
        }
    }

    static Document ComposeEffective(const Document &pristine, const Document &effective,
                                     std::span<const LayerDelta> layers, const BaselineIdentity &identities) {
        Document output = effective;
        CompositionState state(pristine, effective, identities, output, layers);
        std::vector<std::string> errors;
        for (const auto &layer : layers) {
            ValueComposer::Context context;
            std::set<ObjectIdentity> transparent;
            std::set<ObjectIdentity> blocked;
            for (const auto &[identity, change] : layer.objects) {
                if (identity.kind == ObjectIdentity::Kind::FORK) {
                    continue;
                }
                try {
                    if (identity.kind == ObjectIdentity::Kind::ADDED) {
                        if (change.deleted || identity.owner != layer.modId) {
                            throw std::runtime_error(
                                "NDF layer alters an added object outside its declared provenance");
                        }
                        state.ReserveAdded(identity, change.className);
                    } else if (identity.kind == ObjectIdentity::Kind::VANILLA) {
                        const auto original = state.Original(identity);
                        if (!change.deleted) {
                            if (original->className != change.className) {
                                throw std::runtime_error("NDF layers disagree on an object's class");
                            }
                            bool meaningful = false;
                            for (const auto &[property, edit] : change.properties) {
                                CompositionState::PropertyResolver references(state, identity, identity, property);
                                context.SetReferences(&references);
                                try {
                                    meaningful |= ValueComposer::Meaningful(Value(original, property), edit, &context);
                                } catch (...) {
                                    context.SetReferences(nullptr);
                                    throw;
                                }
                                context.SetReferences(nullptr);
                            }
                            if (!meaningful) {
                                transparent.insert(identity);
                                continue;
                            }
                        }
                        state.Targets(identity, true, false);
                    } else {
                        throw std::runtime_error("NDF layer claims an internal physical identity");
                    }
                } catch (const std::exception &error) {
                    blocked.insert(identity);
                    errors.push_back("layer=" + layer.modId + " source=" + SourceDescription(state, identity, change) +
                                     " reason=" + error.what());
                }
            }
            try {
                state.FlushAliases();
            } catch (const std::exception &error) {
                errors.push_back("layer=" + layer.modId + " ownership=" + error.what());
            }

            output.classes.insert(layer.classes.begin(), layer.classes.end());
            output.properties.insert(layer.properties.begin(), layer.properties.end());
            for (const auto &[identity, change] : layer.objects) {
                if (blocked.contains(identity) || transparent.contains(identity) ||
                    identity.kind == ObjectIdentity::Kind::FORK) {
                    continue;
                }
                try {
                    if (change.deleted) {
                        state.Delete(identity);
                        continue;
                    }
                    for (const auto &instance : state.Targets(identity, false)) {
                        PatchInstance(output, state, identity, instance, change, context, layer.modId, errors);
                    }
                } catch (const std::exception &error) {
                    errors.push_back("layer=" + layer.modId + " source=" + SourceDescription(state, identity, change) +
                                     " reason=" + error.what());
                }
            }

            std::set<std::pair<ObjectIdentity, ObjectIdentity>> applied;
            auto applyForks = [&]() {
                std::map<ObjectIdentity, CompositionState::Binding> pending;
                auto admit = [&]() {
                    CompositionState::Binding binding;
                    while (state.TakeFork(binding)) {
                        if (!applied.contains({binding.authored, binding.instance})) {
                            pending.try_emplace(binding.instance, std::move(binding));
                        }
                    }
                };
                admit();
                while (!pending.empty()) {
                    auto entry = pending.extract(pending.begin());
                    const auto binding = std::move(entry.mapped());
                    try {
                        state.PrepareInstance(binding.instance);
                        if (binding.transparent) {
                            applied.emplace(binding.authored, binding.instance);
                            admit();
                            continue;
                        }
                        const auto change = layer.objects.find(binding.authored);
                        if (change != layer.objects.end() &&
                            applied.emplace(binding.authored, binding.instance).second) {
                            if (change->second.deleted) {
                                errors.push_back("layer=" + layer.modId +
                                                 " reason=NDF deletion requires a pristine object");
                            } else {
                                PatchInstance(output, state, binding.authored, binding.instance, change->second,
                                              context, layer.modId, errors);
                            }
                        }
                    } catch (const std::exception &error) {
                        errors.push_back("layer=" + layer.modId + " scoped-instance=" +
                                         CompositionState::InstanceName(binding.instance) + " reason=" + error.what());
                    }
                    admit();
                }
            };
            for (const auto &[identity, change] : layer.objects) {
                if (identity.kind == ObjectIdentity::Kind::FORK) {
                    state.QueueFork(identity);
                }
            }
            applyForks();

            for (const auto &[name, target] : layer.exports) {
                const auto before = pristine.exports.find(name);
                try {
                    if (target && (before == pristine.exports.end() || before->second != *target)) {
                        output.exports.insert_or_assign(name, state.Resolve(*target));
                    } else if (!target && before != pristine.exports.end()) {
                        output.exports.erase(name);
                    }
                } catch (const std::exception &error) {
                    std::string exported;
                    for (const auto &token : name) {
                        if (!exported.empty()) {
                            exported += "/";
                        }
                        exported += token;
                    }
                    errors.push_back("layer=" + layer.modId + " export=" + exported + " reason=" + error.what());
                }
            }
            try {
                state.ApplyTopology(layer.topology);
            } catch (const std::exception &error) {
                errors.push_back("layer=" + layer.modId + " topology=" + error.what());
            }
            applyForks();

            for (const auto &[identity, change] : layer.objects) {
                if (identity.kind == ObjectIdentity::Kind::FORK && state.Targets(identity, false).empty()) {
                    errors.push_back(
                        "layer=" + layer.modId + " source=" + SourceDescription(state, identity, change) +
                        " reason=Unresolved identity: scoped edit has no established incoming reference occurrence");
                }
            }
        }
        if (!errors.empty()) {
            throw CompositionConflict(std::move(errors));
        }
        CompleteSchema(output);
        CheckDescriptorIds(effective, output);
        CheckReferences(output);
        StageIdentity::Publish(output);
        return output;
    }

    static void ValidateInputs(const Document *baseline, const std::optional<LayerDelta::Digest> &digest,
                               std::span<const LayerDelta> layers) {
        if (layers.empty() || (!baseline && (layers.size() != 1 || !layers.front().creation))) {
            throw std::runtime_error("NDF creation requires exactly one authored layer");
        }
        std::set<std::string> owners;
        for (const auto &layer : layers) {
            if (layer.format != 1 || layer.baseline != digest || !owners.insert(layer.modId).second ||
                (digest && layer.creation)) {
                throw std::runtime_error("NDF layers do not share the declared exact baseline and distinct owners");
            }
        }
    }

    static const PortableValue *Value(const Document::Object *object, const LayerDelta::Property &key) {
        if (!object) {
            return nullptr;
        }
        auto found = object->properties.find(key);
        return found == object->properties.end() ? nullptr : &found->second;
    }

    static void Patch(Document::Object &target, const Document::Object *original,
                      const LayerDelta::ObjectChange &change, ValueComposer::Context &context,
                      const Document::Object *initial = nullptr) {
        if (target.className != change.className) {
            throw std::runtime_error("NDF layers disagree on an object's class");
        }
        for (const auto &[property, edit] : change.properties) {
            const auto *previous = Value(&target, property);
            auto value = ValueComposer::Apply(previous, Value(original, property), edit, 0, &context);
            if (value) {
                if (!previous || *value != *previous) {
                    target.properties.insert_or_assign(property, std::move(*value),
                                                       initial ? &initial->properties : nullptr);
                }
            } else if (previous) {
                target.properties.erase(property);
            }
        }
    }

    static void Object(Document &output, const Document &baseline, const std::string &owner,
                       const ObjectIdentity &identity, const LayerDelta::ObjectChange &change,
                       const std::map<std::uint32_t, std::set<ObjectIdentity>> &forks, const Document *effective,
                       ValueComposer::Context &context) {
        const auto origin = ScopedReferences::Origin(identity);
        const auto vanilla = ObjectIdentity::Vanilla(identity.origin);
        auto base = baseline.objects.find(vanilla);
        const auto *original = origin && base != baseline.objects.end() ? &base->second : nullptr;
        if ((origin && !original) || (identity.kind == ObjectIdentity::Kind::ADDED && identity.owner != owner)) {
            throw std::runtime_error("NDF layer alters an object outside its declared provenance");
        }
        if (change.deleted) {
            if (identity.kind != ObjectIdentity::Kind::VANILLA) {
                throw std::runtime_error("NDF deletion requires a vanilla object");
            }
            output.objects.erase(identity);
            return;
        }
        if (effective && origin && !effective->objects.contains(vanilla)) {
            return;
        }
        const auto *initial = effective && origin ? &effective->objects.at(vanilla) : original;
        auto target = output.objects.find(identity);
        if (target == output.objects.end()) {
            if (identity.kind == ObjectIdentity::Kind::VANILLA) {
                auto authored = *original;
                Patch(authored, original, change, context);
                if (authored.properties == original->properties) {
                    return;
                }
            }
            auto currentVanilla = output.objects.find(vanilla);
            auto seed = origin && currentVanilla != output.objects.end() ? currentVanilla->second
                        : initial                                        ? *initial
                                                                         : Document::Object{change.className, {}};
            Patch(seed, original, change, context, initial);
            output.objects.emplace(identity, std::move(seed));
        } else {
            Patch(target->second, original, change, context, initial);
        }
        if (identity.kind == ObjectIdentity::Kind::VANILLA) {
            if (auto matches = forks.find(identity.origin); matches != forks.end()) {
                for (const auto &fork : matches->second) {
                    if (auto found = output.objects.find(fork); found != output.objects.end()) {
                        Patch(found->second, original, change, context, initial);
                    }
                }
            }
        }
    }

    static void CheckBaseline(const Document &pristine, const Document &effective, const Document &output,
                              const LayerDelta &layer, ValueComposer::Context &context) {
        for (const auto &[identity, change] : layer.objects) {
            const auto origin = ScopedReferences::Origin(identity);
            if (!origin) {
                continue;
            }
            const auto vanilla = ObjectIdentity::Vanilla(*origin);
            const auto original = pristine.objects.find(vanilla);
            if (original == pristine.objects.end()) {
                throw std::runtime_error("NDF layer origin is outside its pristine reference");
            }
            auto current = effective.objects.find(vanilla);
            if (change.deleted) {
                if (current == effective.objects.end()) {
                    throw std::runtime_error("Effective NDF baseline cannot establish the layer deletion target");
                }
                continue;
            }
            if (current == effective.objects.end()) {
                auto transparent = original->second;
                Patch(transparent, &original->second, change, context);
                if (identity.kind == ObjectIdentity::Kind::VANILLA &&
                    transparent.properties == original->second.properties) {
                    continue;
                }
                throw std::runtime_error("Effective NDF baseline removed or changed an unprovable object identity");
            }
            if (current->second.className != change.className) {
                throw std::runtime_error("NDF layers disagree on an object's class");
            }
            auto previous = output.objects.find(identity);
            if (previous == output.objects.end() && identity.kind == ObjectIdentity::Kind::FORK) {
                previous = output.objects.find(vanilla);
            }
            const auto *previousObject = previous == output.objects.end() ? nullptr : &previous->second;
            for (const auto &[property, edit] : change.properties) {
                ValueComposer::Validate(Value(&current->second, property), Value(previousObject, property),
                                        Value(&original->second, property), edit, 0, &context);
            }
        }
        for (const auto &[identity, present] : layer.topology) {
            const auto origin = ScopedReferences::Origin(identity);
            if (origin && present != pristine.topology.contains(identity) &&
                !effective.objects.contains(ObjectIdentity::Vanilla(*origin))) {
                throw std::runtime_error("Effective NDF baseline cannot establish the layer topology target");
            }
        }
    }

    static void CompleteSchema(Document &document) {
        for (const auto &[identity, object] : document.objects) {
            document.classes.insert(object.className);
            for (const auto &[property, value] : object.properties) {
                document.properties.insert(property);
            }
        }
        for (const auto &property : document.properties) {
            document.classes.insert(property.first);
        }
    }

    static void CheckReferences(const Document &document) {
        auto require = [&](const ObjectIdentity &identity) {
            if (!document.objects.contains(identity)) {
                throw std::runtime_error("Composed NDF references a removed or unresolved baseline object");
            }
        };
        for (const auto &[identity, object] : document.objects) {
            for (const auto &[property, value] : object.properties) {
                for (const auto &relocation : value.relocations) {
                    if (const auto *target = std::get_if<ObjectIdentity>(&relocation.target)) {
                        require(*target);
                    }
                }
            }
        }
        for (const auto &[name, target] : document.exports) {
            require(target);
        }
        for (const auto &target : document.topology) {
            require(target);
        }
    }

    static std::map<std::vector<std::uint8_t>, std::set<ObjectIdentity>> DescriptorIds(const Document &document) {
        std::map<std::vector<std::uint8_t>, std::set<ObjectIdentity>> ids;
        for (const auto &[identity, object] : document.objects) {
            for (const auto &[key, value] : object.properties) {
                if (key.second == "DescriptorId" && value.type == 0x1a && value.bytes.size() == 16) {
                    ids[value.bytes].insert(identity);
                }
            }
        }
        return ids;
    }

    static void CheckDescriptorIds(const Document &baseline, const Document &output) {
        auto existing = DescriptorIds(baseline);
        for (const auto &[id, identities] : DescriptorIds(output)) {
            if (identities.size() < 2) {
                continue;
            }
            auto before = existing.find(id);
            if (before == existing.end() ||
                !std::includes(before->second.begin(), before->second.end(), identities.begin(), identities.end())) {
                throw std::runtime_error("NDF composition introduces a DescriptorId collision");
            }
        }
    }
};

}
