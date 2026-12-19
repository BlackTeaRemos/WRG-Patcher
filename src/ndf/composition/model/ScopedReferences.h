#pragma once

#include "ValueChange.h"
#include "PreconditionError.h"
#include <algorithm>
#include <optional>

namespace wrg::ndf::composition {

class ScopedReferences final {
public:
    static std::optional<std::uint32_t> Origin(const ObjectIdentity &identity) {
        return identity.kind == ObjectIdentity::Kind::VANILLA || identity.kind == ObjectIdentity::Kind::FORK
                   ? std::optional(identity.origin)
                   : std::nullopt;
    }

    static std::map<std::uint32_t, ObjectIdentity> Difference(const PortableValue &baseline,
                                                              const PortableValue &authored) {
        std::map<std::uint32_t, ObjectIdentity> changes;
        if (!SamePayload(baseline, authored)) {
            return changes;
        }
        for (std::size_t index = 0; index < baseline.relocations.size(); ++index) {
            const auto &original = baseline.relocations[index];
            const auto &changed = authored.relocations[index];
            if (original == changed) {
                continue;
            }
            const auto *vanilla = std::get_if<ObjectIdentity>(&original.target);
            const auto *fork = std::get_if<ObjectIdentity>(&changed.target);
            if (original.offset != changed.offset || !vanilla || !fork ||
                vanilla->kind != ObjectIdentity::Kind::VANILLA || fork->kind != ObjectIdentity::Kind::FORK ||
                vanilla->origin != fork->origin) {
                return {};
            }
            changes.emplace(original.offset, *fork);
        }
        return changes;
    }

    static void Apply(PortableValue &current, const PortableValue &baseline,
                      const std::map<std::uint32_t, ObjectIdentity> &changes) {
        const bool sameAncestry = SameAncestry(current, baseline);
        for (const auto &[offset, target] : changes) {
            if (auto site = Find(current, baseline, offset, target, sameAncestry, false)) {
                current.relocations[*site].target = target;
            }
        }
    }

    static void Validate(const PortableValue *initial, const PortableValue *current, const PortableValue &baseline,
                         const std::map<std::uint32_t, ObjectIdentity> &changes) {
        const bool initialAncestry = initial && SameAncestry(*initial, baseline);
        const bool currentAncestry = current && SameAncestry(*current, baseline);
        for (const auto &[offset, target] : changes) {
            try {
                if (!initial) {
                    throw PreconditionError("Effective NDF baseline removed a scoped reference source");
                }
                Find(*initial, baseline, offset, target, initialAncestry, true);
            } catch (const PreconditionError &) {
                if (!current) {
                    throw;
                }
                Find(*current, baseline, offset, target, currentAncestry, true);
            }
        }
    }

private:
    static bool SameAncestry(const PortableValue &current, const PortableValue &baseline) {
        if (!SamePayload(current, baseline)) {
            return false;
        }
        for (std::size_t index = 0; index < current.relocations.size(); ++index) {
            const auto &entry = current.relocations[index];
            const auto &original = baseline.relocations[index];
            const auto *before = std::get_if<ObjectIdentity>(&original.target);
            const auto *after = std::get_if<ObjectIdentity>(&entry.target);
            if (entry.offset != original.offset ||
                !(before && after ? Origin(*before).has_value() && Origin(*before) == Origin(*after)
                                  : entry.target == original.target)) {
                return false;
            }
        }
        return true;
    }

    static std::optional<std::size_t> Find(const PortableValue &current, const PortableValue &baseline,
                                           std::uint32_t offset, const ObjectIdentity &target, bool sameAncestry,
                                           bool strict) {
        const auto originalSite =
            std::find_if(baseline.relocations.begin(), baseline.relocations.end(), [&](const auto &entry) {
                return entry.offset == offset &&
                       entry.target == PortableValue::Target(ObjectIdentity::Vanilla(target.origin));
            });
        if (target.kind != ObjectIdentity::Kind::FORK || originalSite == baseline.relocations.end()) {
            throw std::runtime_error("NDF scoped reference does not match its vanilla source");
        }
        auto byOrigin = [&](const auto &entry) {
            const auto *identity = std::get_if<ObjectIdentity>(&entry.target);
            return identity && Origin(*identity) == target.origin;
        };
        auto found = std::find_if(current.relocations.begin(), current.relocations.end(), [&](const auto &entry) {
            return sameAncestry ? entry.offset == offset : byOrigin(entry);
        });
        if (found == current.relocations.end() && !sameAncestry) {
            if (strict) {
                throw PreconditionError("Effective NDF baseline removed the scoped reference target");
            }
            return std::nullopt;
        }
        if (found == current.relocations.end() ||
            (!sameAncestry &&
             (std::count_if(current.relocations.begin(), current.relocations.end(), byOrigin) != 1 ||
              std::count_if(baseline.relocations.begin(), baseline.relocations.end(), byOrigin) != 1))) {
            throw PreconditionError("NDF structural edit makes a scoped reference ambiguous");
        }
        return static_cast<std::size_t>(found - current.relocations.begin());
    }

    static bool SamePayload(const PortableValue &left, const PortableValue &right) {
        return left.type == right.type && left.bytes == right.bytes &&
               left.relocations.size() == right.relocations.size();
    }
};

}
