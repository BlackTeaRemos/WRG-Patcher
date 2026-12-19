#pragma once

#include <compare>
#include <cstdint>
#include <string>

namespace wrg::ndf::composition {

struct ObjectIdentity {
    enum class Kind : std::uint8_t { VANILLA, ADDED, FORK, BASELINE, INSTANCE };

    Kind kind{};
    std::string owner;
    std::string local;
    std::uint32_t origin = 0;

    auto operator<=>(const ObjectIdentity &) const = default;

    static ObjectIdentity Vanilla(std::uint32_t index) { return {Kind::VANILLA, {}, {}, index}; }

    static ObjectIdentity Baseline(std::uint32_t index) { return {Kind::BASELINE, {}, {}, index}; }

    static ObjectIdentity Instance(std::uint32_t index) { return {Kind::INSTANCE, {}, {}, index}; }
};

}
