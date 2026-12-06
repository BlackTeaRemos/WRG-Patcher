#pragma once

#include "MapValue.h"
#include "ScopedReferences.h"
#include "ValueReferenceResolver.h"
#include <limits>

namespace wrg::ndf::composition {

class ValueComposer final {
public:
    class Context final {
    public:
        explicit Context(ValueReferenceResolver *references = nullptr) : _references(references) {}

        class Scope final {
        public:
            Scope(Context *context, std::uint32_t offset) : _context(context), _offset(context ? context->_offset : 0) {
                if (_context) {
                    if (offset > UINT32_MAX - _context->_offset) {
                        throw std::runtime_error("NDF reference context exceeds the native offset limit");
                    }
                    _context->_offset += offset;
                }
            }
            ~Scope() {
                if (_context) {
                    _context->_offset = _offset;
                }
            }
            Scope(const Scope &) = delete;
            Scope &operator=(const Scope &) = delete;

        private:
            Context *_context;
            std::uint32_t _offset;
        };

        bool Transparent(const PortableValue *original, const PortableValue &replacement) const {
            return _references && _references->Transparent(original, replacement, _offset);
        }

        void Replace(PortableValue &value, const PortableValue *original, const PortableValue *current) {
            if (_references) {
                _references->Replace(value, original, current, _offset);
            }
        }

        void Rewire(PortableValue &current, const PortableValue &original,
                    const std::map<std::uint32_t, ObjectIdentity> &changes) {
            if (_references) {
                _references->Rewire(current, original, changes, _offset);
            } else {
                ScopedReferences::Apply(current, original, changes);
            }
        }

        void Validate(const PortableValue *current, const PortableValue &original,
                      const std::map<std::uint32_t, ObjectIdentity> &changes) {
            if (_references) {
                _references->Validate(current, original, changes, _offset);
            }
        }

        void SetReferences(ValueReferenceResolver *references) noexcept {
            _references = references;
            _offset = 0;
        }

        bool UsesReferences() const noexcept { return _references != nullptr; }

        PortableValue Key(const PortableValue &value, bool authored) const {
            return _references ? _references->Key(value, authored) : value;
        }

        std::vector<PortableValue> Keys(const MapValue::Entries &pristine, const MapValue::Entries &current) const {
            if (_references) {
                return _references->Keys(pristine, current);
            }
            std::vector<PortableValue> result;
            result.reserve(current.size());
            for (const auto &[key, value] : current) {
                result.push_back(key);
            }
            return result;
        }

        const std::optional<ValueChange> &Normalize(const PortableValue *original, const ValueChange &change) {
            auto found = _normalized.find(&change);
            if (found == _normalized.end() || found->second.first != original) {
                found = _normalized
                            .insert_or_assign(&change,
                                              std::make_pair(original, Diff(original, &change.replacement, 0, false)))
                            .first;
            }
            return found->second.second;
        }

    private:
        ValueReferenceResolver *_references;
        std::uint32_t _offset = 0;
        std::map<const ValueChange *, std::pair<const PortableValue *, std::optional<ValueChange>>> _normalized;
    };

    static bool Meaningful(const PortableValue *original, const ValueChange &change, Context *context = nullptr,
                           unsigned depth = 0) {
        if (depth > 128) {
            throw std::runtime_error("NDF layered map exceeds the maximum nesting");
        }
        if (change.kind == ValueChange::Kind::Replace) {
            if (context && context->Transparent(original, change.replacement)) {
                return false;
            }
            const auto normalized = Diff(original, &change.replacement, depth, false);
            return normalized && (normalized->kind == ValueChange::Kind::Replace ||
                                  Meaningful(original, *normalized, context, depth));
        }
        if (change.kind == ValueChange::Kind::Remove) {
            return original != nullptr;
        }
        if (change.kind == ValueChange::Kind::Rewire) {
            if (!original) {
                throw std::runtime_error("NDF scoped reference has no vanilla source value");
            }
            auto result = *original;
            ScopedReferences::Apply(result, *original, change.references);
            return result != *original;
        }
        if (change.kind != ValueChange::Kind::Map) {
            throw std::runtime_error("Unknown NDF value edit");
        }
        const auto entries = MapValue::Read(original);
        if (!entries) {
            throw std::runtime_error("NDF keyed edit requires an unambiguous vanilla map");
        }
        const auto originals = MapValue::IndexEntries(*entries);
        std::map<const PortableValue *, std::uint32_t, MapValue::KeyLess> offsets;
        std::uint64_t offset = 4;
        for (const auto &[key, value] : *entries) {
            offset += 8ull + key.bytes.size();
            if (offset > UINT32_MAX) {
                throw std::runtime_error("NDF map context exceeds the native offset limit");
            }
            offsets.emplace(&key, static_cast<std::uint32_t>(offset));
            offset += value.bytes.size();
        }
        for (const auto &[key, edit] : change.entries) {
            const auto nested = offsets.find(&key);
            Context::Scope scope(context, nested == offsets.end() ? 0 : nested->second);
            if (Meaningful(At(originals, key), *edit, context, depth + 1)) {
                return true;
            }
        }
        return false;
    }

    static std::optional<PortableValue> Apply(const PortableValue *previous, const PortableValue *original,
                                              const ValueChange &change, unsigned depth = 0,
                                              Context *context = nullptr) {
        if (depth > 128) {
            throw std::runtime_error("NDF layered map exceeds the maximum nesting");
        }
        switch (change.kind) {
        case ValueChange::Kind::Remove:
            return original ? std::nullopt : Copy(previous);
        case ValueChange::Kind::Replace: {
            if (context && context->Transparent(original, change.replacement)) {
                return Copy(previous);
            }
            std::optional<ValueChange> local;
            const auto &normalized = context && !depth ? context->Normalize(original, change)
                                                       : (local = Diff(original, &change.replacement, depth, false));
            if (!normalized) {
                return Copy(previous);
            }
            if (normalized->kind != ValueChange::Kind::Replace) {
                return Apply(previous, original, *normalized, depth, context);
            }
            auto replacement = change.replacement;
            if (context) {
                context->Replace(replacement, original, previous);
            }
            return replacement;
        }
        case ValueChange::Kind::Map: {
            auto baseline = MapValue::Read(original);
            if (!baseline) {
                throw std::runtime_error("NDF keyed edit requires an unambiguous vanilla map");
            }
            return Map(previous, *baseline, change, depth, context);
        }
        case ValueChange::Kind::Rewire:
            return Rewire(previous, original, change.references, context);
        }
        throw std::runtime_error("Unknown NDF value edit");
    }

    static void Validate(const PortableValue *initial, const PortableValue *current, const PortableValue *original,
                         const ValueChange &change, unsigned depth = 0, Context *context = nullptr) {
        if (depth > 128) {
            throw std::runtime_error("NDF layered map exceeds the maximum nesting");
        }
        if (change.kind == ValueChange::Kind::Replace) {
            if (context && context->Transparent(original, change.replacement)) {
                return;
            }
            std::optional<ValueChange> local;
            const auto &normalized = context && !depth ? context->Normalize(original, change)
                                                       : (local = Diff(original, &change.replacement, depth, false));
            if (normalized && normalized->kind != ValueChange::Kind::Replace) {
                Validate(initial, current, original, *normalized, depth, context);
            }
            return;
        }
        if (change.kind == ValueChange::Kind::Remove) {
            return;
        }
        if (change.kind == ValueChange::Kind::Rewire) {
            if (!original) {
                throw std::runtime_error("NDF scoped reference has no vanilla source value");
            }
            if (context && context->UsesReferences()) {
                context->Validate(current, *original, change.references);
            } else {
                ScopedReferences::Validate(initial, current, *original, change.references);
            }
            return;
        }
        if (change.kind != ValueChange::Kind::Map) {
            throw std::runtime_error("Unknown NDF value edit");
        }
        auto baseline = MapValue::Read(original);
        if (!baseline) {
            throw std::runtime_error("NDF keyed edit requires an unambiguous vanilla map");
        }
        const auto originals = MapValue::IndexEntries(*baseline);
        auto first = MapValue::Read(initial);
        auto previous = MapValue::Read(current);
        if (!first && !previous) {
            for (const auto &[key, edit] : change.entries) {
                auto value = At(originals, key);
                if (Meaningful(value, *edit, context, depth + 1)) {
                    throw PreconditionError(
                        "Neither effective baseline nor prior layers establish the required keyed map");
                }
            }
            return;
        }
        if (context && context->UsesReferences()) {
            if (!previous) {
                for (const auto &[key, edit] : change.entries) {
                    const auto value = At(originals, key);
                    if (Meaningful(value, *edit, context, depth + 1)) {
                        throw PreconditionError(
                            "Conflicting authored changes: required keyed map is absent from current composition");
                    }
                }
                return;
            }
            std::map<PortableValue, const PortableValue *> currentValues;
            const auto keys = context->Keys(*baseline, *previous);
            for (std::size_t index = 0; index < previous->size(); ++index) {
                if (!currentValues.emplace(keys[index], &(*previous)[index].second).second) {
                    throw PreconditionError("Ambiguous occurrence: keyed map has duplicate normalized keys");
                }
            }
            std::map<const PortableValue *, std::uint32_t, MapValue::KeyLess> offsets;
            std::uint64_t offset = 4;
            for (const auto &[key, value] : *baseline) {
                offset += 4ull + key.bytes.size() + 4ull;
                if (offset > UINT32_MAX) {
                    throw std::runtime_error("NDF map context exceeds the native offset limit");
                }
                offsets.emplace(&key, static_cast<std::uint32_t>(offset));
                offset += value.bytes.size();
            }
            for (const auto &[key, edit] : change.entries) {
                const auto normalized = context->Key(key, true);
                const auto current = currentValues.find(normalized);
                const auto nested = offsets.find(&key);
                Context::Scope scope(context, nested == offsets.end() ? 0 : nested->second);
                Validate(nullptr, current == currentValues.end() ? nullptr : current->second, At(originals, key), *edit,
                         depth + 1, context);
            }
            return;
        }
        const auto initialValues = first ? MapValue::IndexEntries(*first) : MapValue::Index{};
        const auto currentValues = previous ? MapValue::IndexEntries(*previous) : MapValue::Index{};
        for (const auto &[key, edit] : change.entries) {
            Validate(At(initialValues, key), At(currentValues, key), At(originals, key), *edit, depth + 1, context);
        }
    }

private:
    static std::optional<ValueChange> Diff(const PortableValue *before, const PortableValue *after, unsigned depth,
                                           bool copyReplacement = true) {
        if (depth > 128) {
            throw std::runtime_error("NDF layered map exceeds the maximum nesting");
        }
        if ((!before && !after) || (before && after && *before == *after)) {
            return std::nullopt;
        }
        ValueChange result;
        if (!after) {
            result.kind = ValueChange::Kind::Remove;
            return result;
        }
        if (before) {
            auto references = ScopedReferences::Difference(*before, *after);
            if (!references.empty()) {
                result.kind = ValueChange::Kind::Rewire;
                result.references = std::move(references);
                return result;
            }
            if (before->type == 0x12 && after->type == 0x12) {
                const auto original = MapValue::Read(before);
                const auto replacement = MapValue::Read(after);
                if (original && replacement) {
                    result.kind = ValueChange::Kind::Map;
                    const auto originals = MapValue::IndexEntries(*original);
                    const auto replacements = MapValue::IndexEntries(*replacement);
                    auto left = originals.begin();
                    auto right = replacements.begin();
                    while (left != originals.end() || right != replacements.end()) {
                        const PortableValue *key = nullptr;
                        const PortableValue *beforeValue = nullptr;
                        const PortableValue *afterValue = nullptr;
                        if (right == replacements.end() || (left != originals.end() && *left->first < *right->first)) {
                            key = left->first;
                            beforeValue = left++->second;
                        } else if (left == originals.end() || *right->first < *left->first) {
                            key = right->first;
                            afterValue = right++->second;
                        } else {
                            key = left->first;
                            beforeValue = left++->second;
                            afterValue = right++->second;
                        }
                        auto difference = Diff(beforeValue, afterValue, depth + 1);
                        if (difference) {
                            result.entries.emplace(*key, std::make_unique<ValueChange>(std::move(*difference)));
                        }
                    }
                    return result.entries.empty() ? std::nullopt : std::optional(std::move(result));
                }
            }
        }
        result.kind = ValueChange::Kind::Replace;
        if (copyReplacement) {
            result.replacement = *after;
        }
        return result;
    }

    static std::optional<PortableValue> Copy(const PortableValue *source) {
        return source ? std::optional(*source) : std::nullopt;
    }

    static std::optional<PortableValue> Rewire(const PortableValue *previous, const PortableValue *original,
                                               const std::map<std::uint32_t, ObjectIdentity> &changes,
                                               Context *context) {
        if (!original) {
            throw std::runtime_error("NDF scoped reference has no vanilla source value");
        }
        if (!previous && context && context->UsesReferences()) {
            context->Validate(nullptr, *original, changes);
        }
        auto result = Copy(previous);
        if (result) {
            if (context) {
                context->Rewire(*result, *original, changes);
            } else {
                ScopedReferences::Apply(*result, *original, changes);
            }
        }
        return result;
    }

    static const PortableValue *At(const MapValue::Index &values, const PortableValue &key) {
        auto found = values.find(&key);
        return found == values.end() ? nullptr : found->second;
    }

    static std::optional<PortableValue> Map(const PortableValue *previous, const MapValue::Entries &baseline,
                                            const ValueChange &change, unsigned depth, Context *context) {
        const auto originals = MapValue::IndexEntries(baseline);
        std::map<const PortableValue *, std::uint32_t, MapValue::KeyLess> offsets;
        std::uint64_t offset = 4;
        for (const auto &[key, value] : baseline) {
            offset += 4ull + key.bytes.size() + 4ull;
            if (offset > UINT32_MAX) {
                throw std::runtime_error("NDF map context exceeds the native offset limit");
            }
            offsets.emplace(&key, static_cast<std::uint32_t>(offset));
            offset += value.bytes.size();
        }
        auto current = MapValue::Read(previous);
        if (!current) {
            bool meaningful = false;
            for (const auto &[key, edit] : change.entries) {
                auto original = At(originals, key);
                meaningful |= Meaningful(original, *edit, context, depth + 1);
            }
            if (!meaningful) {
                return Copy(previous);
            }
            if (context && context->UsesReferences()) {
                throw PreconditionError(
                    "Conflicting authored changes: required keyed map has an incompatible current layout");
            }
            current = baseline;
        }
        if (change.entries.size() > current->max_size() - current->size()) {
            throw std::runtime_error("NDF keyed map exceeds the native size limit");
        }
        current->reserve(current->size() + change.entries.size());
        std::map<PortableValue, std::size_t> values, physicalKeys;
        std::vector<bool> removed(current->size(), false);
        auto canonical = [&](const PortableValue &key, bool authored) {
            return context ? context->Key(key, authored) : key;
        };
        const bool reconciled = context && context->UsesReferences();
        const auto contextualKeys = reconciled ? context->Keys(baseline, *current) : std::vector<PortableValue>{};
        for (std::size_t index = 0; index < current->size(); ++index) {
            if (reconciled) {
                physicalKeys.emplace((*current)[index].first, index);
            }
            if (!values.emplace(reconciled ? contextualKeys[index] : (*current)[index].first, index).second) {
                throw PreconditionError("Ambiguous occurrence: effective keyed map has duplicate normalized keys");
            }
        }
        for (const auto &[key, edit] : change.entries) {
            auto normalized = canonical(key, true);
            auto found = values.find(normalized);
            const auto offsetEntry = offsets.find(&key);
            Context::Scope scope(context, offsetEntry == offsets.end() ? 0 : offsetEntry->second);
            auto applied = Apply(found == values.end() ? nullptr : &(*current)[found->second].second,
                                 At(originals, key), *edit, depth + 1, context);
            if (applied) {
                if (found == values.end()) {
                    auto outputKey = key;
                    if (context) {
                        context->Replace(outputKey, nullptr, nullptr);
                    }
                    if (reconciled && physicalKeys.contains(outputKey)) {
                        throw PreconditionError(
                            "Ambiguous occurrence: new authored key aliases an unmatched effective map key");
                    }
                    if (reconciled) {
                        physicalKeys.emplace(outputKey, current->size());
                    }
                    current->emplace_back(std::move(outputKey), std::move(*applied));
                    removed.push_back(false);
                    values.emplace(std::move(normalized), current->size() - 1);
                } else {
                    (*current)[found->second].second = std::move(*applied);
                }
            } else if (found != values.end()) {
                removed[found->second] = true;
                if (reconciled) {
                    physicalKeys.erase((*current)[found->second].first);
                }
                values.erase(found);
            }
        }
        std::size_t retained = 0;
        for (std::size_t index = 0; index < current->size(); ++index) {
            if (!removed[index]) {
                if (retained != index) {
                    (*current)[retained] = std::move((*current)[index]);
                }
                ++retained;
            }
        }
        current->resize(retained);
        return MapValue::Write(*current);
    }
};

}
