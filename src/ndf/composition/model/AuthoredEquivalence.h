#pragma once

#include "Document.h"
#include "MapValue.h"
#include "ReferenceEvidence.h"
#include <algorithm>
#include <deque>
#include <functional>
#include <set>

namespace wrg::ndf::composition {

class AuthoredEquivalence final {
public:
    using Definitions = std::map<ObjectIdentity, const LayerDelta::ObjectChange *>;
    using Protected = std::set<ObjectIdentity>;
    using OriginProtection = std::map<std::string, std::set<std::uint32_t>>;
    static constexpr std::size_t DEFAULT_MAXIMUM_PAIRS = 131072;

    explicit AuthoredEquivalence(const Document &pristine, const Definitions &definitions,
                                 Protected protectedObjects = {}, std::size_t maximumPairs = DEFAULT_MAXIMUM_PAIRS,
                                 OriginProtection protectedOrigins = {})
        : _pristine(pristine), _definitions(definitions), _protected(std::move(protectedObjects)),
          _protectedOrigins(std::move(protectedOrigins)), _maximumPairs(maximumPairs) {}

    bool Equal(const PortableValue &pristine, const PortableValue &authored) const {
        std::deque<Pair> pending;
        if (!Values(pristine, authored, pending)) {
            return false;
        }
        return Prove(std::move(pending));
    }

    bool Copied(std::uint32_t pristine, const ObjectIdentity &authored) const {
        if (authored.kind != ObjectIdentity::Kind::ADDED) {
            return false;
        }
        return Prove(std::deque<Pair>{{pristine, authored}});
    }

    std::string_view ClassName(const ObjectIdentity &identity, bool pristine) const {
        if (pristine || identity.kind == ObjectIdentity::Kind::VANILLA || identity.kind == ObjectIdentity::Kind::FORK) {
            const auto found = _pristine.objects.find(ObjectIdentity::Vanilla(identity.origin));
            return found == _pristine.objects.end() ? std::string_view{} : std::string_view(found->second.className);
        }
        const auto found = _definitions.find(identity);
        return found == _definitions.end() ? std::string_view{} : std::string_view(found->second->className);
    }

    std::size_t Shape(const ObjectIdentity &identity, bool pristine) const {
        const auto key = std::make_pair(identity, pristine);
        if (const auto found = _shapes.find(key); found != _shapes.end()) {
            return found->second;
        }
        std::size_t hash = 2166136261u;
        HashText(hash, ClassName(identity, pristine));
        const bool valid = Properties(identity, pristine, [&](const auto &property, const auto &value) {
            HashText(hash, property.first);
            HashText(hash, property.second);
            HashNumber(hash, value.type);
            HashNumber(hash, value.bytes.size());
            for (const auto byte : value.bytes) {
                HashNumber(hash, byte);
            }
            for (const auto &site : value.relocations) {
                HashNumber(hash, site.offset);
                HashNumber(hash, site.target.index());
                if (const auto target = std::get_if<ObjectIdentity>(&site.target)) {
                    HashText(hash, ClassName(*target, pristine));
                } else if (const auto text = std::get_if<std::string>(&site.target)) {
                    HashText(hash, *text);
                } else {
                    for (const auto &token : std::get<PortableValue::Name>(site.target)) {
                        HashText(hash, token);
                    }
                }
            }
        });
        if (!valid) {
            hash = 0;
        }
        _shapes.emplace(key, hash);
        return hash;
    }

    bool EqualShape(const ObjectIdentity &pristine, const ObjectIdentity &authored) const {
        const auto before = _pristine.objects.find(ObjectIdentity::Vanilla(pristine.origin));
        if (before == _pristine.objects.end() || before->second.className != ClassName(authored, false)) {
            return false;
        }
        auto expected = before->second.properties.begin();
        bool equal = true;
        const bool valid = Properties(authored, false, [&](const auto &property, const auto &value) {
            if (expected == before->second.properties.end() || expected->first != property ||
                !LocalValue(expected->second, value)) {
                equal = false;
            }
            if (expected != before->second.properties.end()) {
                ++expected;
            }
        });
        return valid && equal && expected == before->second.properties.end();
    }

private:
    using Pair = std::pair<std::uint32_t, ObjectIdentity>;

    bool Prove(std::deque<Pair> pending) const {
        const std::vector<Pair> roots(pending.begin(), pending.end());
        if (std::any_of(roots.begin(), roots.end(), [&](const auto &pair) { return _different.contains(pair); })) {
            return false;
        }
        std::set<Pair> visited;
        std::map<Pair, std::vector<Pair>> parents;
        auto reject = [&](const Pair &failed) {
            std::deque<Pair> affected{failed};
            while (!affected.empty()) {
                const auto pair = std::move(affected.front());
                affected.pop_front();
                if (!_different.insert(pair).second) {
                    continue;
                }
                const auto found = parents.find(pair);
                if (found != parents.end()) {
                    affected.insert(affected.end(), found->second.begin(), found->second.end());
                }
            }
        };
        auto different = [&]() {
            return std::any_of(roots.begin(), roots.end(), [&](const auto &pair) { return _different.contains(pair); });
        };
        while (!pending.empty()) {
            const auto pair = std::move(pending.front());
            pending.pop_front();
            if (_different.contains(pair)) {
                const auto found = parents.find(pair);
                if (found != parents.end()) {
                    for (const auto &parent : found->second) {
                        reject(parent);
                    }
                }
                continue;
            }
            if (_equal.contains(pair) || visited.contains(pair)) {
                continue;
            }
            if (visited.size() >= _maximumPairs) {
                if (different()) {
                    return false;
                }
                throw std::runtime_error(
                    "Unresolved authored lineage: exact Added graph proof exceeded its bounded work budget");
            }
            visited.insert(pair);
            const auto &[origin, identity] = pair;
            const auto protectedOrigins = _protectedOrigins.find(identity.owner);
            if (identity.kind != ObjectIdentity::Kind::ADDED || _protected.contains(identity) ||
                _protected.contains(ObjectIdentity::Vanilla(origin)) ||
                (protectedOrigins != _protectedOrigins.end() && protectedOrigins->second.contains(origin))) {
                reject(pair);
                continue;
            }
            const auto before = _pristine.objects.find(ObjectIdentity::Vanilla(origin));
            const auto after = _definitions.find(identity);
            if (before == _pristine.objects.end() || after == _definitions.end() || after->second->deleted ||
                before->second.className != after->second->className ||
                before->second.properties.size() != after->second->properties.size()) {
                reject(pair);
                continue;
            }
            auto expected = before->second.properties.begin();
            for (const auto &[property, edit] : after->second->properties) {
                const auto queued = pending.size();
                if (property.second == "DescriptorId" || expected == before->second.properties.end() ||
                    expected->first != property || edit.kind != ValueChange::Kind::Replace ||
                    !Values(expected->second, edit.replacement, pending)) {
                    reject(pair);
                    break;
                }
                for (auto index = queued; index < pending.size(); ++index) {
                    parents[pending[index]].push_back(pair);
                }
                ++expected;
            }
            if (pending.size() > _maximumPairs) {
                if (different()) {
                    return false;
                }
                throw std::runtime_error(
                    "Unresolved authored lineage: exact Added graph proof exceeded its bounded work budget");
            }
        }
        for (const auto &pair : visited) {
            if (!_different.contains(pair)) {
                _equal.insert(pair);
            }
        }
        return !different();
    }

    bool Values(const PortableValue &before, const PortableValue &after, std::deque<Pair> &pending) const {
        if (before.type != after.type || before.bytes != after.bytes ||
            before.relocations.size() != after.relocations.size()) {
            return false;
        }
        for (std::size_t index = 0; index < before.relocations.size(); ++index) {
            const auto &left = before.relocations[index], &right = after.relocations[index];
            if (left.offset != right.offset || left.target.index() != right.target.index()) {
                return false;
            }
            const auto original = std::get_if<ObjectIdentity>(&left.target);
            if (!original) {
                if (left.target != right.target) {
                    return false;
                }
                continue;
            }
            if (original->kind != ObjectIdentity::Kind::VANILLA) {
                return false;
            }
            const auto &authored = std::get<ObjectIdentity>(right.target);
            if (authored.kind == ObjectIdentity::Kind::VANILLA) {
                if (authored != *original) {
                    return false;
                }
            } else if (authored.kind == ObjectIdentity::Kind::ADDED) {
                pending.emplace_back(original->origin, authored);
            } else {
                return false;
            }
        }
        return true;
    }

    bool LocalValue(const PortableValue &before, const PortableValue &after) const {
        if (before.type != after.type || before.bytes != after.bytes ||
            before.relocations.size() != after.relocations.size()) {
            return false;
        }
        for (std::size_t index = 0; index < before.relocations.size(); ++index) {
            const auto &left = before.relocations[index], &right = after.relocations[index];
            if (left.offset != right.offset || left.target.index() != right.target.index()) {
                return false;
            }
            if (const auto target = std::get_if<ObjectIdentity>(&left.target)) {
                if (ClassName(*target, true) != ClassName(std::get<ObjectIdentity>(right.target), false)) {
                    return false;
                }
            } else if (left.target != right.target) {
                return false;
            }
        }
        return true;
    }

    template <typename Function>
    bool Properties(const ObjectIdentity &identity, bool pristine, Function &&visit) const {
        if (pristine || identity.kind == ObjectIdentity::Kind::VANILLA || identity.kind == ObjectIdentity::Kind::FORK) {
            const auto found = _pristine.objects.find(ObjectIdentity::Vanilla(identity.origin));
            if (found == _pristine.objects.end()) {
                return false;
            }
            for (const auto &[property, value] : found->second.properties) {
                visit(property, value);
            }
            return true;
        }
        const auto found = _definitions.find(identity);
        if (found == _definitions.end() || found->second->deleted || _protected.contains(identity)) {
            return false;
        }
        for (const auto &[property, edit] : found->second->properties) {
            if (edit.kind != ValueChange::Kind::Replace) {
                return false;
            }
            visit(property, edit.replacement);
        }
        return true;
    }

    static void HashNumber(std::size_t &hash, std::size_t value) {
        hash ^= value + 0x9e3779b9u + (hash << 6u) + (hash >> 2u);
    }

    static void HashText(std::size_t &hash, std::string_view text) {
        HashNumber(hash, text.size());
        for (const unsigned char character : text) {
            HashNumber(hash, character);
        }
    }

    const Document &_pristine;
    const Definitions &_definitions;
    Protected _protected;
    OriginProtection _protectedOrigins;
    std::size_t _maximumPairs;
    mutable std::set<Pair> _equal;
    mutable std::set<Pair> _different;
    mutable std::map<std::pair<ObjectIdentity, bool>, std::size_t> _shapes;
};

}
