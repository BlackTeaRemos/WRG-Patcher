#pragma once

#include "PortableValue.h"
#include "../wire/NativeValueLayout.h"
#include <algorithm>
#include <limits>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace wrg::ndf::composition {

class ValueStructure final {
public:
    static constexpr std::size_t NONE = (std::numeric_limits<std::size_t>::max)();

    struct Node {
        std::uint32_t type = 0;
        std::size_t offset = 0;
        std::size_t length = 0;
        std::size_t parent = NONE;
        std::size_t firstChild = NONE;
        std::size_t nextSibling = NONE;
        std::size_t previousSibling = NONE;
        std::size_t firstRelocation = 0;
        std::size_t endRelocation = 0;
        NativeValueLayout::Role role = NativeValueLayout::Role::ROOT;
        std::size_t ordinal = 0;
    };

    explicit ValueStructure(const PortableValue &value, bool preserveKey = false) : _value(value) {
        struct Frame {
            std::size_t node;
            std::size_t lastChild = NONE;
            bool key = false;
        };
        std::vector<Frame> stack;
        stack.reserve(128);
        _relocationNodes.resize(value.relocations.size(), NONE);
        std::size_t relocation = 0;
        ByteReader reader(value.bytes);
        NativeValueLayout::VisitTree(
            reader, value.type,
            [&](const NativeValueLayout::Site &site) {
                if (relocation >= value.relocations.size() || value.relocations[relocation].offset != site.offset) {
                    if (relocation < value.relocations.size() && value.relocations[relocation].offset < site.offset) {
                        throw std::runtime_error("NDF value relocation is outside its native reference role");
                    }
                    return;
                }
                const auto kind = site.kind == NativeValueLayout::ReferenceKind::OBJECT   ? 0u
                                  : site.kind == NativeValueLayout::ReferenceKind::STRING ? 1u
                                                                                          : 2u;
                if (value.relocations[relocation].target.index() != kind || stack.empty()) {
                    throw std::runtime_error("NDF value relocation has an incompatible native reference role");
                }
                _relocationNodes[relocation++] = stack.back().node;
            },
            [&](const NativeValueLayout::ValueSite &site) {
                if (site.entering) {
                    const auto index = _nodes.size();
                    Node node;
                    node.type = site.type;
                    node.offset = site.offset;
                    node.firstRelocation = relocation;
                    node.role = site.role;
                    node.ordinal = site.ordinal;
                    if (!stack.empty()) {
                        auto &parent = stack.back();
                        node.parent = parent.node;
                        node.previousSibling = parent.lastChild;
                        if (parent.lastChild == NONE) {
                            _nodes[parent.node].firstChild = index;
                        } else {
                            _nodes[parent.lastChild].nextSibling = index;
                        }
                        parent.lastChild = index;
                    }
                    const bool key = preserveKey || (!stack.empty() && stack.back().key) ||
                                     site.role == NativeValueLayout::Role::MAP_KEY ||
                                     site.role == NativeValueLayout::Role::PAIR_FIRST;
                    _nodes.push_back(node);
                    stack.push_back({index, NONE, key});
                } else {
                    const auto frame = stack.back();
                    auto &node = _nodes[frame.node];
                    node.length = site.length;
                    node.endRelocation = relocation;
                    stack.pop_back();
                    auto discard = NONE;
                    auto previous = node.previousSibling;
                    if (!frame.key && node.firstRelocation == node.endRelocation) {
                        if (node.role == NativeValueLayout::Role::LIST_ITEM) {
                            discard = frame.node;
                        } else if (node.role == NativeValueLayout::Role::MAP_VALUE && previous != NONE &&
                                   _nodes[previous].firstRelocation == _nodes[previous].endRelocation) {
                            discard = previous;
                            previous = _nodes[previous].previousSibling;
                        }
                    }
                    if (discard != NONE && !stack.empty()) {
                        auto &parent = stack.back();
                        parent.lastChild = previous;
                        if (previous == NONE) {
                            _nodes[parent.node].firstChild = NONE;
                        } else {
                            _nodes[previous].nextSibling = NONE;
                        }
                        _nodes.resize(discard);
                    }
                }
            });
        reader.Finish();
        if (!stack.empty() || relocation != value.relocations.size()) {
            throw std::runtime_error("NDF value contains unresolved relocation layout");
        }
        _objectPrefix.resize(value.relocations.size() + 1, 0);
        _nextObject.resize(value.relocations.size() + 1, NONE);
        for (std::size_t index = 0; index < value.relocations.size(); ++index) {
            _objectPrefix[index + 1] =
                _objectPrefix[index] +
                (std::holds_alternative<ObjectIdentity>(value.relocations[index].target) ? 1u : 0u);
        }
        for (std::size_t index = value.relocations.size(); index; --index) {
            _nextObject[index - 1] = std::holds_alternative<ObjectIdentity>(value.relocations[index - 1].target)
                                         ? index - 1
                                         : _nextObject[index];
        }
    }

    static const PortableValue::Relocation *DirectReference(const PortableValue &value) {
        if (value.type != 0x09) {
            throw std::runtime_error("Direct reference validation received a non-reference value");
        }
        const PortableValue::Relocation *result = nullptr;
        std::size_t relocation = 0;
        ByteReader reader(value.bytes);
        NativeValueLayout::Visit(reader, value.type, [&](const NativeValueLayout::Site &site) {
            if (relocation >= value.relocations.size() || value.relocations[relocation].offset != site.offset) {
                if (relocation < value.relocations.size() && value.relocations[relocation].offset < site.offset) {
                    throw std::runtime_error("NDF value relocation is outside its native reference role");
                }
                return;
            }
            const auto kind = site.kind == NativeValueLayout::ReferenceKind::OBJECT ? 0u : 2u;
            const auto &entry = value.relocations[relocation++];
            if (entry.target.index() != kind) {
                throw std::runtime_error("NDF value relocation has an incompatible native reference role");
            }
            if (kind == 0) {
                result = &entry;
            }
        });
        reader.Finish();
        if (relocation != value.relocations.size()) {
            throw std::runtime_error("NDF value contains unresolved relocation layout");
        }
        return result;
    }

    const PortableValue &Value() const noexcept { return _value; }
    const Node &At(std::size_t index) const { return _nodes.at(index); }
    std::size_t Size() const noexcept { return _nodes.size(); }
    std::size_t RelocationNode(std::size_t index) const { return _relocationNodes.at(index); }

    std::span<const std::uint8_t> Bytes(std::size_t index) const {
        const auto &node = At(index);
        return std::span<const std::uint8_t>(_value.bytes).subspan(node.offset, node.length);
    }

    std::span<const PortableValue::Relocation> Relocations(std::size_t index) const {
        const auto &node = At(index);
        return std::span<const PortableValue::Relocation>(_value.relocations)
            .subspan(node.firstRelocation, node.endRelocation - node.firstRelocation);
    }

    std::size_t ObjectCount(std::size_t index) const {
        const auto &node = At(index);
        return _objectPrefix[node.endRelocation] - _objectPrefix[node.firstRelocation];
    }

    const PortableValue::Relocation *FirstObject(std::size_t index) const {
        const auto &node = At(index);
        const auto first = _nextObject[node.firstRelocation];
        return first == NONE || first >= node.endRelocation ? nullptr : &_value.relocations[first];
    }

    const ObjectIdentity *Object(std::size_t index) const {
        const auto &node = At(index);
        if (node.type != 0x09 || node.endRelocation != node.firstRelocation + 1) {
            return nullptr;
        }
        return std::get_if<ObjectIdentity>(&_value.relocations[node.firstRelocation].target);
    }

    std::string Describe(std::uint32_t offset) const {
        const auto found =
            std::lower_bound(_value.relocations.begin(), _value.relocations.end(), offset,
                             [](const auto &relocation, auto value) { return relocation.offset < value; });
        if (found == _value.relocations.end() || found->offset != offset) {
            return "reference@" + std::to_string(offset);
        }
        auto index = _relocationNodes[static_cast<std::size_t>(found - _value.relocations.begin())];
        std::vector<std::size_t> path;
        while (index != NONE) {
            path.push_back(index);
            index = At(index).parent;
        }
        std::string result = "value";
        for (auto entry = path.rbegin(); entry != path.rend(); ++entry) {
            const auto &node = At(*entry);
            using Role = NativeValueLayout::Role;
            switch (node.role) {
            case Role::ROOT:
                break;
            case Role::LIST_ITEM:
                if (node.type == 0x22 && node.firstChild != NONE) {
                    result += "[" + Preview(node.firstChild) + "]";
                } else {
                    result += "[" + std::to_string(node.ordinal) + "]";
                }
                break;
            case Role::MAP_KEY:
                result += "{" + Preview(*entry) + "}.key";
                break;
            case Role::MAP_VALUE:
                result += "{" + Preview(node.previousSibling) + "}.value";
                break;
            case Role::PAIR_FIRST:
                result += ".first";
                break;
            case Role::PAIR_SECOND:
                result += ".second";
                break;
            case Role::WRAPPED:
                result += ".wrapped";
                break;
            }
        }
        return result + "@" + std::to_string(offset);
    }

private:
    std::string Preview(std::size_t index) const {
        if (index == NONE) {
            return "?";
        }
        const auto &node = At(index);
        if (node.endRelocation == node.firstRelocation + 1) {
            const auto &target = _value.relocations[node.firstRelocation].target;
            if (const auto *text = std::get_if<std::string>(&target)) {
                std::string result = "\"";
                for (std::size_t count = 0; count < text->size() && count < 48; ++count) {
                    const auto character = static_cast<unsigned char>((*text)[count]);
                    result += character < 32 ? '?' : static_cast<char>(character);
                }
                if (text->size() > 48) {
                    result += "...";
                }
                return result + "\"";
            }
            if (const auto *name = std::get_if<PortableValue::Name>(&target)) {
                std::string result = "import:";
                for (const auto &part : *name) {
                    if (result.size() >= 48) {
                        result += "...";
                        break;
                    }
                    result += "/" + part.substr(0, 48 - result.size());
                }
                return result;
            }
            if (std::holds_alternative<ObjectIdentity>(target)) {
                return "object";
            }
        }
        static constexpr char DIGITS[] = "0123456789abcdef";
        std::string result = "type" + std::to_string(node.type) + ":";
        const auto bytes = Bytes(index);
        for (std::size_t count = 0; count < bytes.size() && count < 12; ++count) {
            result += DIGITS[bytes[count] >> 4];
            result += DIGITS[bytes[count] & 15];
        }
        if (bytes.size() > 12) {
            result += "...";
        }
        return result;
    }

    const PortableValue &_value;
    std::vector<Node> _nodes;
    std::vector<std::size_t> _relocationNodes;
    std::vector<std::size_t> _objectPrefix;
    std::vector<std::size_t> _nextObject;
};

}
