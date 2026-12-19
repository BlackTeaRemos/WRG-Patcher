#pragma once

#include "ValueChange.h"

namespace wrg::ndf::composition {

class ValueReferenceResolver {
public:
    using MapEntries = std::vector<std::pair<PortableValue, PortableValue>>;

    virtual ~ValueReferenceResolver() = default;
    virtual bool Transparent(const PortableValue *, const PortableValue &, std::uint32_t) const { return false; }
    virtual void Replace(PortableValue &value, const PortableValue *original, const PortableValue *current,
                         std::uint32_t pristineOffset) = 0;
    virtual void Rewire(PortableValue &current, const PortableValue &original,
                        const std::map<std::uint32_t, ObjectIdentity> &changes, std::uint32_t pristineOffset) = 0;
    virtual void Validate(const PortableValue *current, const PortableValue &original,
                          const std::map<std::uint32_t, ObjectIdentity> &changes, std::uint32_t pristineOffset) = 0;
    virtual PortableValue Key(const PortableValue &value, bool authored) const = 0;
    virtual std::vector<PortableValue> Keys(const MapEntries &pristine, const MapEntries &current) const = 0;
};

}
