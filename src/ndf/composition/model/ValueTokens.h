#pragma once

#include "ReferenceEvidence.h"
#include "ValueStructure.h"
#include <algorithm>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace wrg::ndf::composition {

class ValueTokens final {
public:
    using Equalities = std::map<std::pair<ObjectIdentity, ObjectIdentity>, bool>;

    ValueTokens(const ValueStructure &structure, const ReferenceEvidence &evidence, bool pristine)
        : _structure(structure), _evidence(evidence), _pristine(pristine), _keys(structure.Size()),
          _keysReady(structure.Size(), false), _classes(structure.Size()), _shapes(structure.Size()) {}

    const std::optional<std::string> &Key(std::size_t index) {
        if (_keysReady[index]) {
            return _keys[index];
        }
        _keysReady[index] = true;
        const auto &node = _structure.At(index);
        std::string key;
        Number(key, node.type);
        if (node.firstChild == ValueStructure::NONE) {
            key += 'a';
            const auto bytes = _structure.Bytes(index);
            Text(key, std::string_view(reinterpret_cast<const char *>(bytes.data()), bytes.size()));
            for (const auto &relocation : _structure.Relocations(index)) {
                Number(key, relocation.offset - node.offset);
                Number(key, relocation.target.index());
                if (const auto *target = std::get_if<ObjectIdentity>(&relocation.target)) {
                    const auto identity = _evidence.IdentityKey(*target, _pristine);
                    if (!identity) {
                        return _keys[index];
                    }
                    Text(key, _evidence.ClassName(*target, _pristine));
                    Text(key, *identity);
                } else {
                    Target(key, relocation.target);
                }
            }
        } else if (node.type == 0x12) {
            key += 'm';
            std::vector<std::pair<std::string, std::string>> entries;
            for (auto child = node.firstChild; child != ValueStructure::NONE;) {
                const auto value = _structure.At(child).nextSibling;
                if (value == ValueStructure::NONE) {
                    throw std::runtime_error("Native map key has no value");
                }
                const auto &first = Key(child);
                const auto &second = Key(value);
                if (!first || !second) {
                    return _keys[index];
                }
                entries.emplace_back(*first, *second);
                child = _structure.At(value).nextSibling;
            }
            std::sort(entries.begin(), entries.end());
            for (std::size_t entry = 0; entry < entries.size(); ++entry) {
                if (entry && entries[entry - 1].first == entries[entry].first) {
                    return _keys[index];
                }
                Text(key, entries[entry].first);
                Text(key, entries[entry].second);
            }
        } else {
            key += 's';
            for (auto child = node.firstChild; child != ValueStructure::NONE;
                 child = _structure.At(child).nextSibling) {
                const auto &token = Key(child);
                if (!token) {
                    return _keys[index];
                }
                Text(key, *token);
            }
        }
        _keys[index] = std::move(key);
        return _keys[index];
    }

    const std::string &Class(std::size_t index) {
        if (_classes[index]) {
            return *_classes[index];
        }
        const auto &node = _structure.At(index);
        std::string token;
        Number(token, node.type);
        if (const auto *object = _structure.Object(index)) {
            token += 'o';
            Text(token, _evidence.ClassName(*object, _pristine));
        } else {
            std::vector<std::string> children;
            for (auto child = node.firstChild; child != ValueStructure::NONE;
                 child = _structure.At(child).nextSibling) {
                children.push_back(Class(child));
            }
            if (node.type == 0x11 || node.type == 0x12) {
                std::sort(children.begin(), children.end());
            }
            token += 'v';
            for (const auto &child : children) {
                Text(token, child);
            }
        }
        _classes[index] = std::move(token);
        return *_classes[index];
    }

    std::size_t Shape(std::size_t index) {
        if (_shapes[index]) {
            return *_shapes[index];
        }
        const auto &node = _structure.At(index);
        std::size_t result = node.type;
        if (node.firstChild == ValueStructure::NONE) {
            const auto bytes = _structure.Bytes(index);
            Combine(result, std::hash<std::string_view>{}(
                                std::string_view(reinterpret_cast<const char *>(bytes.data()), bytes.size())));
            for (const auto &relocation : _structure.Relocations(index)) {
                Combine(result, relocation.offset - node.offset);
                Combine(result, relocation.target.index());
                if (const auto *target = std::get_if<ObjectIdentity>(&relocation.target)) {
                    Combine(result, _evidence.Shape(*target, _pristine));
                } else {
                    std::string token;
                    Target(token, relocation.target);
                    Combine(result, std::hash<std::string_view>{}(token));
                }
            }
        } else {
            for (auto child = node.firstChild; child != ValueStructure::NONE;
                 child = _structure.At(child).nextSibling) {
                Combine(result, Shape(child));
            }
        }
        _shapes[index] = result;
        return result;
    }

    static bool EqualShape(const ValueStructure &pristine, std::size_t before, const ValueStructure &effective,
                           std::size_t after, const ReferenceEvidence &evidence, Equalities *equalities = nullptr) {
        const auto &first = pristine.At(before);
        const auto &second = effective.At(after);
        const auto beforeBytes = pristine.Bytes(before);
        const auto afterBytes = effective.Bytes(after);
        if (first.type != second.type || beforeBytes.size() != afterBytes.size() ||
            !std::equal(beforeBytes.begin(), beforeBytes.end(), afterBytes.begin())) {
            return false;
        }
        const auto original = pristine.Relocations(before);
        const auto current = effective.Relocations(after);
        if (original.size() != current.size()) {
            return false;
        }
        for (std::size_t index = 0; index < original.size(); ++index) {
            const auto &left = original[index];
            const auto &right = current[index];
            if (left.offset - first.offset != right.offset - second.offset ||
                left.target.index() != right.target.index()) {
                return false;
            }
            if (const auto *target = std::get_if<ObjectIdentity>(&left.target)) {
                const auto &candidate = std::get<ObjectIdentity>(right.target);
                if (!evidence.Compatible(*target, candidate)) {
                    return false;
                }
                bool equal;
                if (equalities) {
                    const auto [entry, inserted] = equalities->try_emplace(std::make_pair(*target, candidate), false);
                    if (inserted) {
                        entry->second = evidence.EqualShape(*target, candidate);
                    }
                    equal = entry->second;
                } else {
                    equal = evidence.EqualShape(*target, candidate);
                }
                if (!equal) {
                    return false;
                }
            } else if (left.target != right.target) {
                return false;
            }
        }
        return true;
    }

    std::string Role(std::size_t node, std::size_t root) {
        std::vector<std::string> parts;
        while (node != root) {
            const auto &value = _structure.At(node);
            if (value.parent == ValueStructure::NONE) {
                throw std::runtime_error("NDF reference is outside its collection member");
            }
            std::string part(1, static_cast<char>('A' + static_cast<unsigned>(value.role)));
            const auto keyNode =
                value.role == NativeValueLayout::Role::MAP_VALUE
                    ? value.previousSibling
                    : (value.role == NativeValueLayout::Role::LIST_ITEM && value.type == 0x22 ? value.firstChild
                                                                                              : ValueStructure::NONE);
            if (keyNode != ValueStructure::NONE) {
                if (const auto &key = Key(keyNode)) {
                    Text(part, *key);
                }
            }
            parts.push_back(std::move(part));
            node = value.parent;
        }
        std::string result;
        for (auto part = parts.rbegin(); part != parts.rend(); ++part) {
            Text(result, *part);
        }
        return result;
    }

    static void Text(std::string &output, std::string_view value) {
        Number(output, value.size());
        output.append(value);
    }

    static void Combine(std::size_t &fingerprint, std::size_t value) noexcept {
        fingerprint ^= value + 0x9e3779b9u + (fingerprint << 6) + (fingerprint >> 2);
    }

private:
    static void Number(std::string &output, std::size_t value) {
        for (unsigned shift = 0; shift < 8; ++shift) {
            output += static_cast<char>((static_cast<std::uint64_t>(value) >> (shift * 8)) & 0xff);
        }
    }

    static void Target(std::string &output, const PortableValue::Target &target) {
        if (const auto *text = std::get_if<std::string>(&target)) {
            Text(output, *text);
        } else if (const auto *name = std::get_if<PortableValue::Name>(&target)) {
            Number(output, name->size());
            for (const auto &part : *name) {
                Text(output, part);
            }
        }
    }

    const ValueStructure &_structure;
    const ReferenceEvidence &_evidence;
    bool _pristine;
    std::vector<std::optional<std::string>> _keys;
    std::vector<bool> _keysReady;
    std::vector<std::optional<std::string>> _classes;
    std::vector<std::optional<std::size_t>> _shapes;
};

}
