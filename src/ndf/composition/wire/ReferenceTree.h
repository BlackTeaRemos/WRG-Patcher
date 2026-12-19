#pragma once

#include "ByteWriter.h"
#include "../model/PortableValue.h"
#include <algorithm>
#include <map>
#include <set>

namespace wrg::ndf::composition {

class ReferenceTree final {
public:
    using Name = PortableValue::Name;

    static std::map<std::uint32_t, Name> Read(std::span<const std::uint8_t> bytes,
                                             const std::vector<std::string>& tokens) {
        std::map<std::uint32_t, Name> bindings;
        if (!bytes.empty()) {
            std::set<std::size_t> visited;
            Name path;
            ReadNode(bytes, tokens, 0, path, visited, bindings);
        }
        return bindings;
    }

    static std::vector<std::uint8_t> Write(const std::map<Name, std::uint32_t>& bindings,
                                          const std::map<std::string, std::uint32_t>& tokens) {
        if (bindings.empty()) {
            return {};
        }
        std::vector<Node> nodes(1);
        const auto& first = bindings.begin()->first;
        const bool commonRoot = !first.empty() && std::all_of(bindings.begin(), bindings.end(), [&](const auto& entry) {
            return !entry.first.empty() && entry.first.front() == first.front();
        });
        if (commonRoot) {
            nodes.front().token = tokens.at(first.front());
        }
        for (const auto& [name, slot] : bindings) {
            std::size_t current = 0;
            for (std::size_t index = commonRoot ? 1 : 0; index < name.size(); ++index) {
                auto [child, created] = nodes[current].children.try_emplace(name[index], nodes.size());
                current = child->second;
                if (created) {
                    nodes.push_back(Node{tokens.at(name[index]), UINT32_MAX, {}});
                }
            }
            nodes[current].slot = slot;
        }
        ByteWriter writer(ByteWriter::Size(12ull + (nodes.size() - 1ull) * 16));
        WriteNode(writer, nodes, 0, 0);
        return std::move(writer).Finish();
    }

    static std::uint32_t Measure(const std::map<Name, std::uint32_t>& bindings) {
        if (bindings.empty()) {
            return 0;
        }
        const auto& first = bindings.begin()->first;
        const bool commonRoot = !first.empty() && std::all_of(bindings.begin(), bindings.end(), [&](const auto& entry) {
            return !entry.first.empty() && entry.first.front() == first.front();
        });
        std::uint64_t nodes = 1;
        const Name* previous = nullptr;
        for (const auto& [name, slot] : bindings) {
            if (name.size() >= 128u + (commonRoot ? 1u : 0u)) {
                throw std::runtime_error("NDF reference tree is too deep");
            }
            std::size_t shared = commonRoot ? 1 : 0;
            if (previous) {
                while (shared < name.size() && shared < previous->size() && name[shared] == (*previous)[shared]) {
                    ++shared;
                }
            }
            nodes += name.size() - shared;
            previous = &name;
        }
        return ByteWriter::Size(12 + (nodes - 1) * 16);
    }

private:
    struct Node {
        std::uint32_t token = UINT32_MAX;
        std::uint32_t slot = UINT32_MAX;
        std::map<std::string, std::size_t> children;
    };

    static void ReadNode(std::span<const std::uint8_t> bytes, const std::vector<std::string>& tokens,
                           std::size_t offset, Name& path, std::set<std::size_t>& visited,
                           std::map<std::uint32_t, Name>& bindings, unsigned depth = 0) {
        if (depth >= 128 || offset > bytes.size() || !visited.insert(offset).second) {
            throw std::runtime_error("Invalid NDF reference tree");
        }
        ByteReader reader(bytes.subspan(offset));
        const auto token = reader.Word();
        const auto slot = reader.Word();
        const auto count = reader.Count(4);
        if (token != UINT32_MAX) {
            path.push_back(tokens.at(token));
        }
        if (slot != UINT32_MAX) {
            auto [binding, inserted] = bindings.try_emplace(slot, path);
            if (!inserted && binding->second != path) {
                throw std::runtime_error("NDF reference slot has multiple names");
            }
        }
        for (std::size_t index = 0; index < count; ++index) {
            const auto relative = reader.Word();
            if (relative < count * 4 || relative > bytes.size() - offset - 12) {
                throw std::runtime_error("NDF reference child is outside the tree");
            }
            ReadNode(bytes, tokens, offset + 12 + relative, path, visited, bindings, depth + 1);
        }
        if (token != UINT32_MAX) {
            path.pop_back();
        }
    }

    static void WriteNode(ByteWriter& writer, const std::vector<Node>& nodes, std::size_t current, unsigned depth) {
        if (depth >= 128) {
            throw std::runtime_error("NDF reference tree is too deep");
        }
        const auto& node = nodes.at(current);
        writer.Word(node.token);
        writer.Word(node.slot);
        writer.Word(ByteWriter::Size(node.children.size()));
        const auto table = writer.Position();
        for (std::size_t index = 0; index < node.children.size(); ++index) {
            writer.Word(0);
        }
        std::size_t pointer = table;
        for (const auto& child : node.children) {
            writer.Patch(pointer, ByteWriter::Size(writer.Position() - table));
            WriteNode(writer, nodes, child.second, depth + 1);
            pointer += 4;
        }
    }
};

}
