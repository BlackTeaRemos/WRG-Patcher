#pragma once

#include "PortableValue.h"
#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace wrg::ndf::composition {

enum class ReferenceStatus { MATCHED, REMOVED, UNRESOLVED, AMBIGUOUS, INCOMPATIBLE, CONTRADICTORY };

enum class ReferenceEvidenceKind { NONE, DIRECT_ROLE, MAP_KEY, PAIR_KEY, IDENTITY, CLASS, STRUCTURE, MEMBERSHIP };

struct ReferenceDescendant {
    ObjectIdentity target;
    std::string role;
};

struct ReferenceOccurrencePair {
    std::uint32_t pristineOffset;
    std::uint32_t effectiveOffset;
};

struct OccurrenceMatch {
    std::uint32_t pristineOffset = 0;
    std::optional<std::uint32_t> effectiveOffset;
    ReferenceStatus status = ReferenceStatus::UNRESOLVED;
    ReferenceEvidenceKind evidence = ReferenceEvidenceKind::NONE;
    std::string context;
    std::vector<std::uint32_t> candidates;
    std::size_t candidateCount = 0;
};

class ReferenceEvidence {
public:
    virtual ~ReferenceEvidence() = default;
    virtual bool Related(const ObjectIdentity &pristine, const ObjectIdentity &effective) const = 0;
    virtual bool Compatible(const ObjectIdentity &pristine, const ObjectIdentity &effective) const = 0;
    virtual std::string_view ClassName(const ObjectIdentity &identity, bool pristine) const = 0;
    virtual std::optional<std::string> IdentityKey(const ObjectIdentity &identity, bool pristine) const = 0;
    virtual std::size_t Shape(const ObjectIdentity &identity, bool pristine) const = 0;
    virtual bool EqualShape(const ObjectIdentity &pristine, const ObjectIdentity &effective) const = 0;

    virtual void RelatedTargets(const ObjectIdentity &, std::vector<ObjectIdentity> &) const {}

    virtual void Descendants(const ObjectIdentity &, bool, std::vector<ReferenceDescendant> &) const {}

    virtual bool ProveLocalRoles(const PortableValue &, const PortableValue &,
                                 std::span<const ReferenceOccurrencePair>) const {
        return false;
    }

    virtual bool ProveUnchangedRegion(const PortableValue &, const PortableValue &,
                                      std::span<const ReferenceOccurrencePair>, bool) const {
        return false;
    }
};

inline std::string_view ReferenceStatusName(ReferenceStatus status) noexcept {
    switch (status) {
    case ReferenceStatus::MATCHED:
        return "matched";
    case ReferenceStatus::REMOVED:
        return "removed";
    case ReferenceStatus::UNRESOLVED:
        return "unresolved identity";
    case ReferenceStatus::AMBIGUOUS:
        return "ambiguous occurrence";
    case ReferenceStatus::INCOMPATIBLE:
        return "incompatible class or value role";
    case ReferenceStatus::CONTRADICTORY:
        return "contradictory identity";
    }
    return "unknown";
}

inline std::string_view ReferenceEvidenceName(ReferenceEvidenceKind evidence) noexcept {
    switch (evidence) {
    case ReferenceEvidenceKind::NONE:
        return "none";
    case ReferenceEvidenceKind::DIRECT_ROLE:
        return "identified parent and reference role";
    case ReferenceEvidenceKind::MAP_KEY:
        return "semantic map key";
    case ReferenceEvidenceKind::PAIR_KEY:
        return "semantic pair key";
    case ReferenceEvidenceKind::IDENTITY:
        return "established identity";
    case ReferenceEvidenceKind::CLASS:
        return "unique class membership";
    case ReferenceEvidenceKind::STRUCTURE:
        return "unique exact structure within identified ownership";
    case ReferenceEvidenceKind::MEMBERSHIP:
        return "unambiguous collection membership";
    }
    return "unknown";
}

}
