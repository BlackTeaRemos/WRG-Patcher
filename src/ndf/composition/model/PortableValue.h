#pragma once

#include "ObjectIdentity.h"

#include <compare>
#include <variant>
#include <vector>

namespace wrg::ndf::composition {

struct PortableValue {
    using Name = std::vector<std::string>;
    using Target = std::variant<ObjectIdentity, std::string, Name>;

    struct Relocation {
        std::uint32_t offset;
        Target target;
        auto operator<=>(const Relocation&) const = default;
    };

    std::uint32_t type = 0;
    std::vector<std::uint8_t> bytes;
    std::vector<Relocation> relocations;

    auto operator<=>(const PortableValue&) const = default;
};

}
