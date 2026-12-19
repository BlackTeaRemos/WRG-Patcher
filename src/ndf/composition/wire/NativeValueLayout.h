#pragma once

#include "ByteReader.h"

namespace wrg::ndf::composition {

class NativeValueLayout final {
public:
    enum class ReferenceKind { OBJECT, STRING, IMPORT };
    enum class Role { ROOT, LIST_ITEM, MAP_KEY, MAP_VALUE, PAIR_FIRST, PAIR_SECOND, WRAPPED };

    struct Site {
        std::size_t offset;
        std::size_t width;
        ReferenceKind kind;
    };

    struct ValueSite {
        std::uint32_t type;
        std::size_t offset;
        std::size_t length;
        Role role;
        std::size_t ordinal;
        unsigned depth;
        bool entering;
    };

    template <typename Visitor> static void Visit(ByteReader &reader, std::uint32_t type, Visitor &&visitor) {
        auto valueVisitor = [](const ValueSite &) {};
        Walk(reader, type, visitor, valueVisitor, 0, Role::ROOT, 0);
    }

    template <typename ReferenceVisitor, typename ValueVisitor>
    static void VisitTree(ByteReader &reader, std::uint32_t type, ReferenceVisitor &&referenceVisitor,
                          ValueVisitor &&valueVisitor) {
        Walk(reader, type, referenceVisitor, valueVisitor, 0, Role::ROOT, 0);
    }

private:
    template <typename ReferenceVisitor, typename ValueVisitor>
    static void Walk(ByteReader &reader, std::uint32_t type, ReferenceVisitor &referenceVisitor,
                     ValueVisitor &valueVisitor, unsigned depth, Role role, std::size_t ordinal) {
        if (depth >= 128) {
            throw std::runtime_error("NDF property nesting exceeds the format limit");
        }
        const auto start = reader.Position();
        valueVisitor(ValueSite{type, start, 0, role, ordinal, depth, true});
        Payload(reader, type, referenceVisitor, valueVisitor, depth);
        valueVisitor(ValueSite{type, start, reader.Position() - start, role, ordinal, depth, false});
    }

    template <typename ReferenceVisitor, typename ValueVisitor>
    static void Payload(ByteReader &reader, std::uint32_t type, ReferenceVisitor &referenceVisitor,
                        ValueVisitor &valueVisitor, unsigned depth) {
        switch (type) {
        case 0x00:
        case 0x01:
            reader.Read(1);
            return;
        case 0x18:
        case 0x19:
            reader.Read(2);
            return;
        case 0x02:
        case 0x03:
        case 0x05:
        case 0x0d:
            reader.Read(4);
            return;
        case 0x07:
        case 0x1c:
            referenceVisitor(Site{reader.Position(), 4, ReferenceKind::STRING});
            reader.Read(4);
            return;
        case 0x04:
        case 0x06:
        case 0x13:
        case 0x1d:
        case 0x1f:
        case 0x21:
            reader.Read(8);
            return;
        case 0x0b:
            reader.Read(12);
            return;
        case 0x0c:
        case 0x1a:
        case 0x25:
            reader.Read(16);
            return;
        case 0x0f:
            reader.Read(64);
            return;
        case 0x09: {
            const bool import = reader.Word() == 0xaaaaaaaa;
            const std::size_t width = import ? 4 : 8;
            referenceVisitor(Site{reader.Position(), width, import ? ReferenceKind::IMPORT : ReferenceKind::OBJECT});
            reader.Read(width);
            return;
        }
        case 0x08:
        case 0x14: {
            const auto length = reader.Word();
            if (type == 0x08 && length % 2) {
                throw std::runtime_error("NDF UTF-16 byte length is odd");
            }
            reader.Read(length);
            return;
        }
        case 0x11:
        case 0x12: {
            const auto count = reader.Count(type == 0x12 ? 10 : 5);
            for (std::size_t entry = 0; entry < count; ++entry) {
                Walk(reader, reader.Word(), referenceVisitor, valueVisitor, depth + 1,
                     type == 0x12 ? Role::MAP_KEY : Role::LIST_ITEM, entry);
                if (type == 0x12) {
                    Walk(reader, reader.Word(), referenceVisitor, valueVisitor, depth + 1, Role::MAP_VALUE, entry);
                }
            }
            return;
        }
        case 0x22:
            Walk(reader, reader.Word(), referenceVisitor, valueVisitor, depth + 1, Role::PAIR_FIRST, 0);
            Walk(reader, reader.Word(), referenceVisitor, valueVisitor, depth + 1, Role::PAIR_SECOND, 1);
            return;
        case 0x23:
            Walk(reader, reader.Word(), referenceVisitor, valueVisitor, depth + 1, Role::WRAPPED, 0);
            return;
        default:
            throw std::runtime_error("Unknown NDF property type");
        }
    }
};

}
