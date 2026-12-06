#pragma once

#include "PortableValue.h"

#include <map>
#include <memory>

namespace wrg::ndf::composition {

struct ValueChange {
public:
    ValueChange() = default;
    ValueChange(const ValueChange&) = delete;
    ValueChange& operator=(const ValueChange&) = delete;
    ValueChange(ValueChange&&) = default;
    ValueChange& operator=(ValueChange&&) = default;

    enum class Kind : std::uint8_t { Remove, Replace, Map, Rewire };

    Kind kind{};
    PortableValue replacement;
    std::map<PortableValue, std::unique_ptr<ValueChange>> entries;
    std::map<std::uint32_t, ObjectIdentity> references;
};

}
