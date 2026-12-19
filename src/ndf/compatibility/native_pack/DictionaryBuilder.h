#pragma once

#include "../../composition/wire/ByteWriter.h"
#include <algorithm>
#include <array>
#include <span>
#include <string_view>
#include <vector>

namespace wrg::ndf {

class DictionaryBuilder final {
public:
    struct Member {
        std::string_view name;
        std::uint32_t offset;
        std::uint32_t length;
        std::array<std::uint8_t, 16> checksum;
    };

    static std::vector<std::uint8_t> Build(std::span<const Member> members) {
        if (members.empty()) { return {}; }
        std::vector<const Member*> ordered;
        ordered.reserve(members.size());
        for (const auto& member : members) {
            if (member.name.empty() || member.name.size() > 1024) {
                throw std::runtime_error("Invalid virtual archive dictionary member name");
            }
            ordered.push_back(&member);
        }
        std::sort(ordered.begin(), ordered.end(), [](const Member* left, const Member* right) {
            return std::lexicographical_compare(left->name.begin(), left->name.end(),
                right->name.begin(), right->name.end(), [](unsigned char a, unsigned char b) {
                    return RANKS[a] < RANKS[b];
                });
        });
        for (std::size_t index = 1; index < ordered.size(); ++index) {
            if (ordered[index - 1]->name == ordered[index]->name) {
                throw std::runtime_error("Duplicate virtual archive member path");
            }
        }
        composition::ByteWriter writer;
        writer.Word(10);
        const std::array<std::uint8_t, 6> reserved{};
        writer.Bytes(reserved);
        Children(writer, ordered, 0);
        return std::move(writer).Finish();
    }

private:
    static constexpr auto RANKS = [] {
        std::array<std::uint16_t, 256> ranks{};
        constexpr std::string_view ORDER = "\\-.0123456789_ abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ";
        for (std::size_t index = 0; index < ranks.size(); ++index) {
            ranks[index] = static_cast<std::uint16_t>(ORDER.size() + index);
        }
        for (std::size_t index = 0; index < ORDER.size(); ++index) {
            ranks[static_cast<unsigned char>(ORDER[index])] = static_cast<std::uint16_t>(index);
        }
        return ranks;
    }();

    static void Name(composition::ByteWriter& writer, std::string_view part) {
        writer.RawText(part);
        writer.RawText(std::string_view("\0\0", 2 - (part.size() % 2)));
    }

    static void FinishEntry(composition::ByteWriter& writer, std::size_t start, bool last) {
        if (writer.Position() > 64u * 1024u * 1024u) {
            throw std::runtime_error("Virtual archive dictionary exceeds the native limit");
        }
        if (!last) {
            writer.Patch(start + 4, composition::ByteWriter::Size(writer.Position() - start));
        }
    }

    static void Leaf(composition::ByteWriter& writer, const Member& member, std::string_view part, bool last) {
        const auto start = writer.Position();
        writer.Word(0);
        writer.Word(0);
        writer.Word(member.offset);
        writer.Word(0);
        writer.Word(member.length);
        writer.Word(0);
        writer.Bytes(member.checksum);
        Name(writer, part);
        FinishEntry(writer, start, last);
    }

    static void Children(composition::ByteWriter& writer, std::span<const Member* const> members,
                         std::size_t prefix) {
        if (members.front()->name.size() == prefix) {
            Leaf(writer, *members.front(), {}, members.size() == 1);
            members = members.subspan(1);
        }
        while (!members.empty()) {
            const auto& first = *members.front();
            std::size_t count = 1;
            while (count < members.size() && members[count]->name[prefix] == first.name[prefix]) {
                ++count;
            }
            const auto& lastMember = *members[count - 1];
            auto end = prefix + 1;
            const auto limit = (std::min)(first.name.size(), lastMember.name.size());
            while (end < limit && first.name[end] == lastMember.name[end]) { ++end; }
            const auto part = first.name.substr(prefix, end - prefix);
            const bool last = count == members.size();
            if (count == 1 && end == first.name.size()) {
                Leaf(writer, first, part, last);
            } else {
                const auto start = writer.Position();
                writer.Word(composition::ByteWriter::Size(8 + part.size() + 2 - (part.size() % 2)));
                writer.Word(0);
                Name(writer, part);
                Children(writer, members.first(count), end);
                FinishEntry(writer, start, last);
            }
            members = members.subspan(count);
        }
    }
};

}
