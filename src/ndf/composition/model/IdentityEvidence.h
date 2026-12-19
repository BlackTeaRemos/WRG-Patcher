#pragma once

#include "Document.h"
#include <algorithm>
#include <functional>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string_view>
#include <unordered_map>

namespace wrg::ndf::composition {

class IdentityEvidence final {
public:
    struct Record {
        const Document::Object *object = nullptr;
        std::size_t shape = 0;
        std::vector<std::string> descriptors;
        std::vector<std::string> keys;
        std::optional<std::uint32_t> anchor;
        std::string sharedIdentity;
        bool duplicate = false;
        bool contradictory = false;
    };

    using Pair = std::pair<std::uint32_t, std::uint32_t>;

    IdentityEvidence(const Document &pristine, const Document &effective) : _pristine(pristine), _effective(effective) {
        Index(pristine, true);
        Index(effective, false);
        EstablishAnchors();
        IndexExactCandidates();
    }

    const Record *Find(const ObjectIdentity &identity, bool pristine) const {
        if (identity.kind != (pristine ? ObjectIdentity::Kind::VANILLA : ObjectIdentity::Kind::BASELINE)) {
            return nullptr;
        }
        const auto &records = pristine ? _pristineRecords : _effectiveRecords;
        const auto found = records.find(identity.origin);
        return found == records.end() ? nullptr : &found->second;
    }

    bool Compatible(const ObjectIdentity &pristine, const ObjectIdentity &effective) const {
        const auto *before = Find(pristine, true);
        const auto *after = Find(effective, false);
        if (!before || !after || before->contradictory || after->contradictory ||
            before->object->className != after->object->className) {
            return false;
        }
        if ((before->anchor && *before->anchor != effective.origin) ||
            (after->anchor && *after->anchor != pristine.origin)) {
            return false;
        }
        return before->descriptors.empty() || after->descriptors.empty() || before->descriptors == after->descriptors;
    }

    std::string_view ClassName(const ObjectIdentity &identity, bool pristine) const {
        const auto *record = Find(identity, pristine);
        return record ? std::string_view(record->object->className) : std::string_view{};
    }

    std::optional<std::string> IdentityKey(const ObjectIdentity &identity, bool pristine) const {
        const auto *record = Find(identity, pristine);
        if (!record || record->contradictory || record->keys.empty()) {
            return std::nullopt;
        }
        return record->sharedIdentity.empty() ? record->keys.front() : record->sharedIdentity;
    }

    std::size_t Shape(const ObjectIdentity &identity, bool pristine) const {
        const auto *record = Find(identity, pristine);
        return record ? record->shape : 0;
    }

    bool EqualShape(const ObjectIdentity &pristine, const ObjectIdentity &effective) const {
        const auto *before = Find(pristine, true);
        const auto *after = Find(effective, false);
        if (!before || !after || before->object->className != after->object->className ||
            before->object->properties.size() != after->object->properties.size()) {
            return false;
        }
        auto left = before->object->properties.begin();
        auto right = after->object->properties.begin();
        for (; left != before->object->properties.end(); ++left, ++right) {
            if (left->first != right->first || !SameValue(left->second, right->second)) {
                return false;
            }
        }
        return true;
    }

    const std::vector<std::uint32_t> &ClassCandidates(std::uint32_t origin) const {
        static const std::vector<std::uint32_t> empty;
        const auto *record = Find(ObjectIdentity::Vanilla(origin), true);
        if (!record) {
            return empty;
        }
        const auto found = _effectiveClasses.find(record->object->className);
        return found == _effectiveClasses.end() ? empty : found->second;
    }

    const std::vector<std::uint32_t> &ExplicitCandidates(std::uint32_t origin) const {
        static const std::vector<std::uint32_t> empty;
        const auto found = _rejectedCandidates.find(origin);
        return found == _rejectedCandidates.end() ? empty : found->second;
    }

    const std::vector<Pair> &Anchors() const { return _anchors; }
    const std::vector<Pair> &ExactCandidates() const { return _exactCandidates; }

    std::string Describe(const ObjectIdentity &identity, bool pristine) const {
        std::ostringstream text;
        text << ClassName(identity, pristine) << (pristine ? " pristine-slot=" : " baseline-instance=")
             << identity.origin;
        if (const auto *record = Find(identity, pristine)) {
            for (std::size_t index = 0; index < (std::min)(record->keys.size(), std::size_t{3}); ++index) {
                text << " " << record->keys[index];
            }
            if (record->keys.size() > 3) {
                text << " additional-identities=" << record->keys.size() - 3;
            }
            if (record->anchor) {
                text << " explicit-counterpart=" << *record->anchor;
            }
            if (record->duplicate) {
                text << " duplicate-explicit-evidence";
            }
            if (record->contradictory) {
                text << " contradictory-explicit-evidence";
            }
        }
        return text.str();
    }

private:
    using Records = std::unordered_map<std::uint32_t, Record>;
    using Keys = std::map<std::string, std::vector<std::uint32_t>>;
    using Shapes = std::unordered_map<std::size_t, std::vector<std::uint32_t>>;

    static std::string DescriptorKey(const PortableValue &value) {
        constexpr char HEX[] = "0123456789abcdef";
        std::string result = "descriptor:";
        result.reserve(result.size() + value.bytes.size() * 2);
        for (const auto byte : value.bytes) {
            result.push_back(HEX[byte >> 4]);
            result.push_back(HEX[byte & 15]);
        }
        return result;
    }

    static std::string ExportKey(const PortableValue::Name &name) {
        std::string result = "export:";
        for (const auto &token : name) {
            result += std::to_string(token.size()) + ":" + token;
        }
        return result;
    }

    static void Combine(std::size_t &fingerprint, std::size_t value) {
        fingerprint ^= value + 0x9e3779b9u + (fingerprint << 6) + (fingerprint >> 2);
    }

    std::size_t Fingerprint(const Document &document, const Document::Object &object) {
        const bool pristine = &document == &_pristine;
        const std::hash<std::string_view> hash;
        std::size_t result = hash(object.className);
        for (const auto &[key, value] : object.properties) {
            Combine(result, hash(key.first));
            Combine(result, hash(key.second));
            Combine(result, value.type);
            Combine(result, value.bytes.size());
            if (!value.bytes.empty()) {
                Combine(result,
                        hash(std::string_view(reinterpret_cast<const char *>(value.bytes.data()), value.bytes.size())));
            }
            for (const auto &relocation : value.relocations) {
                Combine(result, relocation.offset);
                Combine(result, relocation.target.index());
                if (const auto *target = std::get_if<ObjectIdentity>(&relocation.target)) {
                    const auto *record = Find(*target, pristine);
                    if (!record) {
                        throw std::out_of_range("NDF reference has no native object in its document");
                    }
                    Combine(result, hash(record->object->className));
                } else if (const auto *text = std::get_if<std::string>(&relocation.target)) {
                    Combine(result, hash(*text));
                } else {
                    const auto &name = std::get<PortableValue::Name>(relocation.target);
                    Combine(result, name.size());
                    for (const auto &token : name) {
                        Combine(result, hash(token));
                    }
                }
            }
        }
        return result;
    }

    bool SameValue(const PortableValue &before, const PortableValue &after) const {
        if (before.type != after.type || before.bytes != after.bytes ||
            before.relocations.size() != after.relocations.size()) {
            return false;
        }
        for (std::size_t index = 0; index < before.relocations.size(); ++index) {
            const auto &left = before.relocations[index];
            const auto &right = after.relocations[index];
            if (left.offset != right.offset || left.target.index() != right.target.index()) {
                return false;
            }
            if (const auto *target = std::get_if<ObjectIdentity>(&left.target)) {
                if (ClassName(*target, true) != ClassName(std::get<ObjectIdentity>(right.target), false)) {
                    return false;
                }
            } else if (left.target != right.target) {
                return false;
            }
        }
        return true;
    }

    void Index(const Document &document, bool pristine) {
        auto &records = pristine ? _pristineRecords : _effectiveRecords;
        auto &keys = pristine ? _pristineKeys : _effectiveKeys;
        auto &shapes = pristine ? _pristineShapes : _effectiveShapes;
        records.reserve(document.objects.size());
        shapes.reserve(document.objects.size());
        for (const auto &[identity, object] : document.objects) {
            if (identity.kind != (pristine ? ObjectIdentity::Kind::VANILLA : ObjectIdentity::Kind::BASELINE)) {
                throw std::runtime_error("Baseline identity index received a non-native physical identity");
            }
            records[identity.origin].object = &object;
            if (!pristine) {
                _effectiveClasses[object.className].push_back(identity.origin);
            }
        }
        for (const auto &[identity, object] : document.objects) {
            auto &record = records.at(identity.origin);
            record.shape = Fingerprint(document, object);
            shapes[record.shape].push_back(identity.origin);
            for (const auto &[property, value] : object.properties) {
                if (property.second == "DescriptorId" && value.type == 0x1a && value.bytes.size() == 16 &&
                    value.relocations.empty()) {
                    record.descriptors.push_back(DescriptorKey(value));
                }
            }
            std::sort(record.descriptors.begin(), record.descriptors.end());
            record.descriptors.erase(std::unique(record.descriptors.begin(), record.descriptors.end()),
                                     record.descriptors.end());
            record.keys = record.descriptors;
        }
        for (const auto &[name, identity] : document.exports) {
            records.at(identity.origin).keys.push_back(ExportKey(name));
        }
        for (const auto &[identity, object] : document.objects) {
            auto &record = records.at(identity.origin);
            std::sort(record.keys.begin(), record.keys.end());
            record.keys.erase(std::unique(record.keys.begin(), record.keys.end()), record.keys.end());
            for (const auto &key : record.keys) {
                keys[key].push_back(identity.origin);
            }
        }
        for (const auto &[key, identities] : keys) {
            if (identities.size() > 1) {
                for (const auto identity : identities) {
                    records.at(identity).duplicate = true;
                }
            }
        }
    }

    void EstablishAnchors() {
        std::map<std::uint32_t, std::set<std::uint32_t>> forward, reverse;
        for (const auto &[key, origins] : _pristineKeys) {
            const auto found = _effectiveKeys.find(key);
            if (found == _effectiveKeys.end()) {
                continue;
            }
            const auto &instances = found->second;
            if (origins.size() == 1 && instances.size() == 1) {
                forward[origins.front()].insert(instances.front());
                reverse[instances.front()].insert(origins.front());
            } else {
                for (const auto origin : origins) {
                    _pristineRecords.at(origin).duplicate = true;
                    auto &candidates = _rejectedCandidates[origin];
                    for (const auto instance : instances) {
                        if (candidates.size() == 8) {
                            break;
                        }
                        if (std::find(candidates.begin(), candidates.end(), instance) == candidates.end()) {
                            candidates.push_back(instance);
                        }
                    }
                }
                for (const auto instance : instances) {
                    _effectiveRecords.at(instance).duplicate = true;
                }
            }
        }
        for (const auto &[origin, instances] : forward) {
            if (instances.size() > 1) {
                _pristineRecords.at(origin).contradictory = true;
                for (const auto instance : instances) {
                    _effectiveRecords.at(instance).contradictory = true;
                }
            }
        }
        for (const auto &[instance, origins] : reverse) {
            if (origins.size() > 1) {
                _effectiveRecords.at(instance).contradictory = true;
                for (const auto origin : origins) {
                    _pristineRecords.at(origin).contradictory = true;
                }
            }
        }
        for (const auto &[origin, instances] : forward) {
            if (instances.size() != 1) {
                continue;
            }
            const auto instance = *instances.begin();
            auto &before = _pristineRecords.at(origin);
            auto &after = _effectiveRecords.at(instance);
            if (before.contradictory || after.contradictory) {
                continue;
            }
            if (ClassName(ObjectIdentity::Vanilla(origin), true) !=
                    ClassName(ObjectIdentity::Baseline(instance), false) ||
                (!before.descriptors.empty() && !after.descriptors.empty() &&
                 before.descriptors != after.descriptors)) {
                before.contradictory = after.contradictory = true;
                continue;
            }
            before.anchor = instance;
            after.anchor = origin;
            for (const auto &key : before.keys) {
                const auto found = _effectiveKeys.find(key);
                if (found != _effectiveKeys.end() && found->second.size() == 1 && _pristineKeys.at(key).size() == 1 &&
                    found->second.front() == instance) {
                    before.sharedIdentity = after.sharedIdentity = key;
                    break;
                }
            }
            _anchors.emplace_back(origin, instance);
        }
        for (const auto &[origin, instances] : forward) {
            if (!_pristineRecords.at(origin).contradictory) {
                continue;
            }
            auto &candidates = _rejectedCandidates[origin];
            candidates.clear();
            for (const auto instance : instances) {
                if (candidates.size() == 8) {
                    break;
                }
                candidates.push_back(instance);
            }
        }
        for (auto &[origin, candidates] : _rejectedCandidates) {
            std::sort(candidates.begin(), candidates.end());
        }
    }

    void IndexExactCandidates() {
        auto uniqueAnonymous = [](const std::vector<std::uint32_t> &identities,
                                  const Records &records) -> std::optional<std::uint32_t> {
            std::optional<std::uint32_t> result;
            for (const auto identity : identities) {
                if (!records.at(identity).keys.empty()) {
                    continue;
                }
                if (result) {
                    return std::nullopt;
                }
                result = identity;
            }
            return result;
        };
        for (const auto &[shape, origins] : _pristineShapes) {
            const auto origin = uniqueAnonymous(origins, _pristineRecords);
            if (!origin) {
                continue;
            }
            const auto found = _effectiveShapes.find(shape);
            if (found == _effectiveShapes.end()) {
                continue;
            }
            const auto instance = uniqueAnonymous(found->second, _effectiveRecords);
            if (!instance) {
                continue;
            }
            const auto before = ObjectIdentity::Vanilla(*origin);
            const auto after = ObjectIdentity::Baseline(*instance);
            if (Compatible(before, after) && EqualShape(before, after)) {
                _exactCandidates.emplace_back(*origin, *instance);
            }
        }
        std::sort(_exactCandidates.begin(), _exactCandidates.end());
        _pristineShapes.clear();
        _effectiveShapes.clear();
        _pristineShapes.rehash(0);
        _effectiveShapes.rehash(0);
        _pristineKeys.clear();
        _effectiveKeys.clear();
    }

    const Document &_pristine;
    const Document &_effective;
    Records _pristineRecords;
    Records _effectiveRecords;
    Keys _pristineKeys;
    Keys _effectiveKeys;
    Shapes _pristineShapes;
    Shapes _effectiveShapes;
    std::unordered_map<std::string_view, std::vector<std::uint32_t>> _effectiveClasses;
    std::map<std::uint32_t, std::vector<std::uint32_t>> _rejectedCandidates;
    std::vector<Pair> _anchors;
    std::vector<Pair> _exactCandidates;
};

}
