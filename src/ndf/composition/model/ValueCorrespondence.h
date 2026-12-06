#pragma once

#include "ReferenceEvidence.h"
#include "ValueTokens.h"
#include <algorithm>
#include <array>
#include <map>
#include <optional>
#include <set>
#include <span>
#include <utility>
#include <vector>

namespace wrg::ndf::composition {

class ValueCorrespondence final {
public:
    using Matches = std::map<std::uint32_t, OccurrenceMatch>;

    static Matches Match(const PortableValue &pristine, const PortableValue *effective,
                         const ReferenceEvidence &evidence) {
        if (std::none_of(pristine.relocations.begin(), pristine.relocations.end(), [](const auto &relocation) {
                return std::holds_alternative<ObjectIdentity>(relocation.target);
            })) {
            return {};
        }
        if (pristine.type == 0x09 && (!effective || effective->type == 0x09)) {
            const auto *before = ValueStructure::DirectReference(pristine);
            if (!before) {
                return {};
            }
            const auto *after = effective ? ValueStructure::DirectReference(*effective) : nullptr;
            OccurrenceMatch match;
            match.pristineOffset = before->offset;
            match.evidence = ReferenceEvidenceKind::DIRECT_ROLE;
            if (!after) {
                match.status = ReferenceStatus::REMOVED;
            } else {
                const auto &origin = std::get<ObjectIdentity>(before->target);
                const auto &instance = std::get<ObjectIdentity>(after->target);
                if (evidence.Compatible(origin, instance)) {
                    match.status = ReferenceStatus::MATCHED;
                    match.effectiveOffset = after->offset;
                    if (evidence.Related(origin, instance)) {
                        match.evidence = ReferenceEvidenceKind::IDENTITY;
                    }
                } else {
                    match.status = evidence.ClassName(origin, true) == evidence.ClassName(instance, false)
                                       ? ReferenceStatus::CONTRADICTORY
                                       : ReferenceStatus::INCOMPATIBLE;
                    match.candidates.push_back(after->offset);
                    match.candidateCount = 1;
                }
            }
            if (match.status != ReferenceStatus::MATCHED) {
                match.context = "value@" + std::to_string(before->offset);
            }
            Matches result;
            result.emplace(before->offset, std::move(match));
            return result;
        }
        return Matcher(pristine, effective, evidence).Run();
    }

    static std::optional<std::string> Key(const PortableValue &value, const ReferenceEvidence &evidence,
                                          bool pristine) {
        const ValueStructure structure(value, true);
        ValueTokens tokens(structure, evidence, pristine);
        return tokens.Key(0);
    }

    static std::string Describe(const PortableValue &value, std::uint32_t offset) {
        return ValueStructure(value).Describe(offset);
    }

private:
    static constexpr std::size_t NONE = ValueStructure::NONE;
    static constexpr std::size_t MAXIMUM_DIAGNOSTIC_CANDIDATES = 8;

    struct Member {
        std::size_t first = NONE;
        std::size_t second = NONE;
    };

    struct ObjectAnchor {
        ObjectIdentity target;
        std::string role;
        auto operator<=>(const ObjectAnchor &) const = default;
    };

    struct Anchors {
        std::map<std::string, std::vector<std::size_t>> identities;
        std::map<ObjectAnchor, std::vector<std::size_t>> objects;
        std::vector<bool> known;
    };

    class Matcher final {
    public:
        Matcher(const PortableValue &pristine, const PortableValue *effective, const ReferenceEvidence &evidence)
            : _pristine(pristine), _evidence(evidence), _originalTokens(_pristine, evidence, true) {
            if (effective) {
                _effective.emplace(*effective);
                _currentTokens.emplace(*_effective, evidence, false);
            }
        }

        Matches Run() {
            for (const auto &relocation : _pristine.Value().relocations) {
                if (std::holds_alternative<ObjectIdentity>(relocation.target)) {
                    OccurrenceMatch match;
                    match.pristineOffset = relocation.offset;
                    _matches.emplace(relocation.offset, std::move(match));
                }
            }
            if (_effective) {
                Node(0, 0, ReferenceEvidenceKind::DIRECT_ROLE);
            } else {
                Reject({0, NONE}, ReferenceStatus::REMOVED, ReferenceEvidenceKind::DIRECT_ROLE, {});
            }
            for (auto &[offset, match] : _matches) {
                if (match.status != ReferenceStatus::MATCHED) {
                    match.context = _pristine.Describe(offset);
                }
            }
            return std::move(_matches);
        }

    private:
        static std::array<std::size_t, 2> Parts(const Member &member) { return {member.first, member.second}; }

        static std::vector<Member> Members(const ValueStructure &structure, std::size_t root) {
            std::vector<Member> result;
            const auto map = structure.At(root).type == 0x12;
            for (auto child = structure.At(root).firstChild; child != NONE;) {
                if (map) {
                    const auto value = structure.At(child).nextSibling;
                    if (value == NONE) {
                        throw std::runtime_error("Native map entry has no value role");
                    }
                    result.push_back({child, value});
                    child = structure.At(value).nextSibling;
                } else {
                    result.push_back({child, NONE});
                    child = structure.At(child).nextSibling;
                }
            }
            return result;
        }

        static const PortableValue::Relocation *FirstObject(const ValueStructure &structure, const Member &member) {
            auto *result = structure.FirstObject(member.first);
            return result || member.second == NONE ? result : structure.FirstObject(member.second);
        }

        static void Append(std::vector<std::size_t> &members, std::size_t member) {
            if (members.empty() || members.back() != member) {
                members.push_back(member);
            }
        }

        static std::string Class(ValueTokens &tokens, const Member &member) {
            std::string result;
            ValueTokens::Text(result, tokens.Class(member.first));
            if (member.second != NONE) {
                ValueTokens::Text(result, tokens.Class(member.second));
            }
            return result;
        }

        static std::size_t Shape(ValueTokens &tokens, const Member &member) {
            auto result = tokens.Shape(member.first);
            if (member.second != NONE) {
                ValueTokens::Combine(result, tokens.Shape(member.second));
            }
            return result;
        }

        bool EqualShape(const Member &before, const Member &after) const {
            return (before.second == NONE) == (after.second == NONE) &&
                   ValueTokens::EqualShape(_pristine, before.first, *_effective, after.first, _evidence,
                                           &_shapeEqualities) &&
                   (before.second == NONE || ValueTokens::EqualShape(_pristine, before.second, *_effective,
                                                                     after.second, _evidence, &_shapeEqualities));
        }

        std::optional<std::string> MemberKey(const ValueStructure &structure, ValueTokens &tokens,
                                             const Member &member) {
            if (member.second != NONE) {
                return tokens.Key(member.first);
            }
            const auto &node = structure.At(member.first);
            if (node.type != 0x22 || node.firstChild == NONE) {
                return std::nullopt;
            }
            return tokens.Key(node.firstChild);
        }

        bool Allowed(const Member &before, const Member &after) {
            const auto oldKey = MemberKey(_pristine, _originalTokens, before);
            const auto newKey = MemberKey(*_effective, *_currentTokens, after);
            return !oldKey || !newKey || *oldKey == *newKey;
        }

        void Reject(const Member &original, ReferenceStatus status, ReferenceEvidenceKind evidence,
                    std::span<const Member> candidates) {
            for (const auto part : Parts(original)) {
                if (part == NONE) {
                    continue;
                }
                for (const auto &relocation : _pristine.Relocations(part)) {
                    if (!std::holds_alternative<ObjectIdentity>(relocation.target)) {
                        continue;
                    }
                    auto &match = _matches.at(relocation.offset);
                    match.status = status;
                    match.evidence = evidence;
                    match.effectiveOffset.reset();
                    match.candidateCount = candidates.size();
                    match.candidates.clear();
                    if (!_effective) {
                        continue;
                    }
                    for (std::size_t index = 0; index < candidates.size() && index < MAXIMUM_DIAGNOSTIC_CANDIDATES;
                         ++index) {
                        if (const auto *candidate = FirstObject(*_effective, candidates[index])) {
                            match.candidates.push_back(candidate->offset);
                        }
                    }
                }
            }
        }

        void Pair(const Member &original, const Member &current, ReferenceEvidenceKind evidence) {
            if ((original.second == NONE) != (current.second == NONE)) {
                const std::array candidates{current};
                Reject(original, ReferenceStatus::INCOMPATIBLE, evidence, candidates);
                return;
            }
            Node(original.first, current.first, evidence);
            if (original.second != NONE) {
                Node(original.second, current.second, evidence);
            }
        }

        void Node(std::size_t original, std::size_t current, ReferenceEvidenceKind evidence) {
            if (!_pristine.ObjectCount(original)) {
                return;
            }
            const auto &before = _pristine.At(original);
            const auto &after = _effective->At(current);
            const std::array candidates{Member{current, NONE}};
            if (before.type != after.type) {
                Reject({original, NONE}, ReferenceStatus::INCOMPATIBLE, evidence, candidates);
                return;
            }
            if (before.type == 0x09) {
                const auto *target = _pristine.Object(original);
                const auto *candidate = _effective->Object(current);
                if (!target) {
                    return;
                }
                if (!candidate) {
                    Reject({original, NONE}, ReferenceStatus::REMOVED, evidence, {});
                    return;
                }
                if (!_evidence.Compatible(*target, *candidate)) {
                    const auto status = _evidence.ClassName(*target, true) != _evidence.ClassName(*candidate, false)
                                            ? ReferenceStatus::INCOMPATIBLE
                                            : ReferenceStatus::CONTRADICTORY;
                    Reject({original, NONE}, status, evidence, candidates);
                    return;
                }
                const auto *beforeReference = _pristine.FirstObject(original);
                const auto *afterReference = _effective->FirstObject(current);
                auto &match = _matches.at(beforeReference->offset);
                match.effectiveOffset = afterReference->offset;
                match.status = ReferenceStatus::MATCHED;
                match.evidence = _evidence.Related(*target, *candidate) ? ReferenceEvidenceKind::IDENTITY : evidence;
                match.context.clear();
                match.candidates.clear();
                match.candidateCount = 0;
                return;
            }
            if (before.type == 0x11 || before.type == 0x12) {
                if (!_effective->ObjectCount(current)) {
                    Reject({original, NONE}, ReferenceStatus::REMOVED, evidence, {});
                } else {
                    Collection(original, current);
                }
                return;
            }
            auto left = before.firstChild;
            auto right = after.firstChild;
            while (left != NONE && right != NONE) {
                if (_pristine.At(left).role != _effective->At(right).role) {
                    Reject({left, NONE}, ReferenceStatus::INCOMPATIBLE, evidence, candidates);
                } else {
                    Node(left, right, evidence);
                }
                left = _pristine.At(left).nextSibling;
                right = _effective->At(right).nextSibling;
            }
            while (left != NONE) {
                Reject({left, NONE}, ReferenceStatus::REMOVED, evidence, {});
                left = _pristine.At(left).nextSibling;
            }
        }

        void Collection(std::size_t original, std::size_t current) {
            auto before = Members(_pristine, original);
            auto after = Members(*_effective, current);
            const auto keyEvidence =
                _pristine.At(original).type == 0x12 ? ReferenceEvidenceKind::MAP_KEY : ReferenceEvidenceKind::PAIR_KEY;
            std::map<std::string, std::vector<Member>> originalKeys;
            std::map<std::string, std::vector<Member>> currentKeys;
            bool keyed = true;
            for (const auto &member : before) {
                const auto key = MemberKey(_pristine, _originalTokens, member);
                if (!key) {
                    keyed = false;
                    break;
                }
                originalKeys[*key].push_back(member);
            }
            if (keyed) {
                for (const auto &member : after) {
                    const auto key = MemberKey(*_effective, *_currentTokens, member);
                    if (!key) {
                        keyed = false;
                        break;
                    }
                    currentKeys[*key].push_back(member);
                }
            }
            if (!keyed) {
                Group(before, after, ReferenceEvidenceKind::MEMBERSHIP, _pristine.At(original).type == 0x11);
                return;
            }
            for (const auto &[key, members] : originalKeys) {
                const auto found = currentKeys.find(key);
                if (found == currentKeys.end()) {
                    for (const auto &member : members) {
                        Reject(member, ReferenceStatus::REMOVED, keyEvidence, {});
                    }
                } else if (members.size() == 1 && found->second.size() == 1) {
                    Pair(members.front(), found->second.front(), keyEvidence);
                } else {
                    Group(members, found->second, keyEvidence);
                }
            }
        }

        Anchors Index(const std::vector<Member> &members, const ValueStructure &structure, ValueTokens &tokens,
                      bool pristine) {
            Anchors result;
            result.known.resize(members.size(), false);
            for (std::size_t member = 0; member < members.size(); ++member) {
                const auto parts = Parts(members[member]);
                for (std::size_t part = 0; part < parts.size(); ++part) {
                    const auto root = parts[part];
                    if (root == NONE) {
                        continue;
                    }
                    const auto &node = structure.At(root);
                    for (auto relocation = node.firstRelocation; relocation < node.endRelocation; ++relocation) {
                        const auto *target =
                            std::get_if<ObjectIdentity>(&structure.Value().relocations[relocation].target);
                        if (!target) {
                            continue;
                        }
                        std::string role(1, static_cast<char>('0' + part));
                        role += tokens.Role(structure.RelocationNode(relocation), root);
                        Append(result.objects[ObjectAnchor{*target, role}], member);
                        if (const auto key = _evidence.IdentityKey(*target, pristine)) {
                            std::string identity = role;
                            ValueTokens::Text(identity, _evidence.ClassName(*target, pristine));
                            ValueTokens::Text(identity, *key);
                            Append(result.identities[identity], member);
                            result.known[member] = true;
                        }
                    }
                }
            }
            return result;
        }

        Anchors DescendantIndex(const Anchors &parents, bool pristine, const std::vector<bool> &skip) {
            struct Contributor {
                std::size_t member = NONE;
                bool ambiguous = false;
                std::vector<std::string_view> roles;
            };
            std::map<ObjectIdentity, Contributor> contributors;
            for (const auto &[anchor, members] : parents.objects) {
                auto &contributor = contributors[anchor.target];
                if (members.size() != 1 || (contributor.member != NONE && contributor.member != members.front())) {
                    contributor.ambiguous = true;
                } else {
                    contributor.member = members.front();
                    contributor.roles.push_back(anchor.role);
                }
            }
            Anchors result;
            result.known.resize(skip.size(), false);
            std::vector<ReferenceDescendant> children;
            for (const auto &[parent, contributor] : contributors) {
                if (contributor.ambiguous || contributor.member == NONE || skip[contributor.member]) {
                    continue;
                }
                std::string roles;
                for (const auto role : contributor.roles) {
                    ValueTokens::Text(roles, role);
                }
                const auto [role, created] = _descendantRoles.try_emplace(std::move(roles), _descendantRoles.size());
                const auto prefix = std::to_string(role->second) + ":";
                children.clear();
                _evidence.Descendants(parent, pristine, children);
                for (const auto &child : children) {
                    std::string qualified = prefix;
                    ValueTokens::Text(qualified, child.role);
                    Append(result.objects[ObjectAnchor{child.target, qualified}], contributor.member);
                    if (const auto key = _evidence.IdentityKey(child.target, pristine)) {
                        ValueTokens::Text(qualified, _evidence.ClassName(child.target, pristine));
                        ValueTokens::Text(qualified, *key);
                        Append(result.identities[qualified], contributor.member);
                    }
                }
            }
            return result;
        }

        void Identities(const std::vector<Member> &before, const std::vector<Member> &after,
                        std::vector<bool> &originalUsed, std::vector<bool> &currentUsed,
                        std::vector<bool> &originalKnown, std::vector<std::size_t> &correspondence) {
            auto originals = Index(before, _pristine, _originalTokens, true);
            const auto current = Index(after, *_effective, *_currentTokens, false);
            originalKnown = originals.known;
            std::vector<std::set<std::size_t>> proposals(before.size());
            for (const auto &[identity, members] : originals.identities) {
                const auto found = current.identities.find(identity);
                if (members.size() == 1 && found != current.identities.end() && found->second.size() == 1) {
                    const auto first = members.front();
                    const auto second = found->second.front();
                    if (Allowed(before[first], after[second])) {
                        proposals[first].insert(second);
                    }
                }
            }
            for (const auto &[anchor, members] : originals.objects) {
                if (members.size() != 1) {
                    continue;
                }
                auto [held, inserted] = _relatedTargets.try_emplace(anchor.target);
                if (inserted) {
                    _evidence.RelatedTargets(anchor.target, held->second);
                }
                const auto &targets = held->second;
                const auto first = members.front();
                std::set<std::size_t> candidates;
                for (const auto &target : targets) {
                    if (!_evidence.Related(anchor.target, target)) {
                        continue;
                    }
                    const auto found = current.objects.find(ObjectAnchor{target, anchor.role});
                    if (found == current.objects.end()) {
                        continue;
                    }
                    for (const auto second : found->second) {
                        if (Allowed(before[first], after[second])) {
                            candidates.insert(second);
                            if (candidates.size() > 1) {
                                break;
                            }
                        }
                    }
                    if (candidates.size() > 1) {
                        break;
                    }
                }
                originalKnown[first] = originalKnown[first] || !candidates.empty();
                if (candidates.size() == 1) {
                    proposals[first].insert(*candidates.begin());
                }
            }
            std::vector<bool> strong(before.size(), false);
            for (std::size_t first = 0; first < before.size(); ++first) {
                strong[first] = originalKnown[first] || !proposals[first].empty();
            }
            if (std::any_of(strong.begin(), strong.end(), [](bool identified) { return !identified; })) {
                std::vector<bool> currentStrong(after.size(), false);
                for (std::size_t first = 0; first < before.size(); ++first) {
                    if (strong[first] && proposals[first].size() == 1) {
                        currentStrong[*proposals[first].begin()] = true;
                    }
                }
                const auto descendantBefore = DescendantIndex(originals, true, strong);
                const auto descendantAfter = DescendantIndex(current, false, currentStrong);
                for (const auto &[identity, members] : descendantBefore.identities) {
                    const auto found = descendantAfter.identities.find(identity);
                    if (members.size() == 1 && !strong[members.front()] && found != descendantAfter.identities.end() &&
                        found->second.size() == 1 && Allowed(before[members.front()], after[found->second.front()])) {
                        proposals[members.front()].insert(found->second.front());
                    }
                }
                for (const auto &[anchor, members] : descendantBefore.objects) {
                    if (members.size() != 1 || strong[members.front()]) {
                        continue;
                    }
                    auto [held, inserted] = _relatedTargets.try_emplace(anchor.target);
                    if (inserted) {
                        _evidence.RelatedTargets(anchor.target, held->second);
                    }
                    std::set<std::size_t> candidates;
                    for (const auto &target : held->second) {
                        const auto found = descendantAfter.objects.find(ObjectAnchor{target, anchor.role});
                        if (found == descendantAfter.objects.end() || !_evidence.Related(anchor.target, target)) {
                            continue;
                        }
                        for (const auto second : found->second) {
                            if (Allowed(before[members.front()], after[second])) {
                                candidates.insert(second);
                                if (candidates.size() > 1) {
                                    break;
                                }
                            }
                        }
                        if (candidates.size() > 1) {
                            break;
                        }
                    }
                    if (candidates.size() == 1) {
                        proposals[members.front()].insert(*candidates.begin());
                    }
                }
            }
            std::vector<std::size_t> claims(after.size(), 0);
            for (const auto &proposal : proposals) {
                if (proposal.size() == 1) {
                    ++claims[*proposal.begin()];
                }
            }
            for (std::size_t first = 0; first < proposals.size(); ++first) {
                const auto &proposal = proposals[first];
                if (proposal.size() > 1) {
                    std::vector<Member> candidates;
                    candidates.reserve(proposal.size());
                    for (const auto second : proposal) {
                        candidates.push_back(after[second]);
                    }
                    Reject(before[first], ReferenceStatus::AMBIGUOUS, ReferenceEvidenceKind::IDENTITY, candidates);
                    originalUsed[first] = true;
                } else if (proposal.size() == 1 && claims[*proposal.begin()] == 1) {
                    const auto second = *proposal.begin();
                    Pair(before[first], after[second], ReferenceEvidenceKind::IDENTITY);
                    originalUsed[first] = true;
                    currentUsed[second] = true;
                    if (Matched(before[first])) {
                        correspondence[first] = second;
                    }
                }
            }
        }

        bool Matched(const Member &member) const {
            bool observed = false;
            for (const auto part : Parts(member)) {
                if (part == NONE) {
                    continue;
                }
                for (const auto &relocation : _pristine.Relocations(part)) {
                    if (std::holds_alternative<ObjectIdentity>(relocation.target)) {
                        observed = true;
                        if (_matches.at(relocation.offset).status != ReferenceStatus::MATCHED) {
                            return false;
                        }
                    }
                }
            }
            return observed;
        }

        bool RegionPair(const Member &before, const Member &after, std::vector<ReferenceOccurrencePair> &occurrences) {
            if (!Allowed(before, after) || !EqualShape(before, after)) {
                return false;
            }
            const auto first = Parts(before);
            const auto second = Parts(after);
            for (std::size_t part = 0; part < first.size(); ++part) {
                if (first[part] == NONE) {
                    continue;
                }
                const auto original = _pristine.Relocations(first[part]);
                const auto current = _effective->Relocations(second[part]);
                for (std::size_t index = 0; index < original.size(); ++index) {
                    if (std::holds_alternative<ObjectIdentity>(original[index].target)) {
                        occurrences.push_back({original[index].offset, current[index].offset});
                    }
                }
            }
            return true;
        }

        void ExactGroups(const std::vector<Member> &before, const std::vector<Member> &after,
                         std::vector<bool> &originalUsed, std::vector<bool> &currentUsed,
                         const std::vector<bool> &originalKnown, std::vector<std::size_t> &correspondence,
                         const std::map<std::string, std::vector<std::size_t>> &originalClasses,
                         const std::map<std::string, std::vector<std::size_t>> &currentClasses) {
            for (const auto &[type, members] : originalClasses) {
                const auto found = currentClasses.find(type);
                if (found == currentClasses.end()) {
                    continue;
                }
                std::map<std::size_t, std::vector<std::size_t>> originalShapes, currentShapes;
                bool complete = true;
                for (const auto member : members) {
                    if (!originalUsed[member]) {
                        complete &= !originalKnown[member];
                        originalShapes[Shape(_originalTokens, before[member])].push_back(member);
                    }
                }
                for (const auto member : found->second) {
                    if (!currentUsed[member]) {
                        currentShapes[Shape(*_currentTokens, after[member])].push_back(member);
                    }
                }
                if (!complete || originalShapes.size() < 2 || originalShapes.size() != currentShapes.size()) {
                    continue;
                }
                std::vector<std::pair<std::size_t, std::size_t>> pairs;
                std::vector<ReferenceOccurrencePair> occurrences;
                for (const auto &[shape, originals] : originalShapes) {
                    const auto candidate = currentShapes.find(shape);
                    if (candidate == currentShapes.end() || originals.size() != candidate->second.size()) {
                        complete = false;
                        break;
                    }
                    const auto &currents = candidate->second;
                    if (originals.size() == 1) {
                        if (!RegionPair(before[originals.front()], after[currents.front()], occurrences)) {
                            complete = false;
                            break;
                        }
                        pairs.emplace_back(originals.front(), currents.front());
                        continue;
                    }
                    for (const auto first : originals) {
                        if (!Allowed(before[first], after[currents.front()]) ||
                            !EqualShape(before[first], after[currents.front()])) {
                            complete = false;
                            break;
                        }
                    }
                    if (!complete) {
                        break;
                    }
                    for (const auto second : currents) {
                        if (!Allowed(before[originals.front()], after[second]) ||
                            !EqualShape(before[originals.front()], after[second])) {
                            complete = false;
                            break;
                        }
                    }
                    if (!complete) {
                        break;
                    }
                }
                if (!complete || pairs.empty() ||
                    (!_evidence.ProveLocalRoles(_pristine.Value(), _effective->Value(), occurrences) &&
                     !_evidence.ProveUnchangedRegion(_pristine.Value(), _effective->Value(), occurrences, false))) {
                    continue;
                }
                for (const auto &[first, second] : pairs) {
                    Pair(before[first], after[second], ReferenceEvidenceKind::STRUCTURE);
                    originalUsed[first] = currentUsed[second] = true;
                    correspondence[first] = second;
                }
            }
        }

        static std::pair<std::size_t, std::size_t> RegionBytes(const ValueStructure &structure,
                                                               const std::vector<Member> &members, std::size_t first,
                                                               std::size_t end) {
            const auto &parent = structure.At(structure.At(members.front().first).parent);
            const auto begin =
                first ? structure.At(members[first - 1].first).offset + structure.At(members[first - 1].first).length
                      : parent.offset + 4;
            const auto finish =
                end == members.size() ? parent.offset + parent.length : structure.At(members[end].first).offset - 4;
            return {begin, finish};
        }

        bool OrderedPayload(const std::vector<Member> &before, std::size_t first, std::size_t end,
                            const std::vector<Member> &after, std::size_t currentFirst, std::size_t currentEnd) const {
            const auto [begin, finish] = RegionBytes(_pristine, before, first, end);
            const auto [currentBegin, currentFinish] = RegionBytes(*_effective, after, currentFirst, currentEnd);
            if (finish < begin || currentFinish < currentBegin || finish - begin != currentFinish - currentBegin) {
                return false;
            }
            const auto &original = _pristine.Value();
            const auto &current = _effective->Value();
            if (!std::equal(original.bytes.begin() + begin, original.bytes.begin() + finish,
                            current.bytes.begin() + currentBegin)) {
                return false;
            }
            auto lower = [](const auto &relocations, std::size_t offset) {
                return std::lower_bound(relocations.begin(), relocations.end(), offset,
                                        [](const auto &relocation, auto value) { return relocation.offset < value; });
            };
            auto left = lower(original.relocations, begin);
            auto right = lower(current.relocations, currentBegin);
            const auto leftEnd = lower(original.relocations, finish);
            const auto rightEnd = lower(current.relocations, currentFinish);
            while (left != leftEnd && right != rightEnd) {
                if (left->offset - begin != right->offset - currentBegin ||
                    left->target.index() != right->target.index() ||
                    (!std::holds_alternative<ObjectIdentity>(left->target) && left->target != right->target)) {
                    return false;
                }
                ++left;
                ++right;
            }
            return left == leftEnd && right == rightEnd;
        }

        void OrderedRegions(const std::vector<Member> &before, const std::vector<Member> &after,
                            std::vector<bool> &originalUsed, std::vector<bool> &currentUsed,
                            const std::vector<bool> &originalKnown, std::vector<std::size_t> &correspondence) {
            std::vector<std::pair<std::size_t, std::size_t>> anchors;
            std::vector<std::size_t> currentAnchors(after.size() + 1, 0);
            for (std::size_t first = 0; first < correspondence.size(); ++first) {
                if (correspondence[first] != NONE) {
                    anchors.emplace_back(first, correspondence[first]);
                    ++currentAnchors[correspondence[first] + 1];
                }
            }
            if (anchors.empty()) {
                return;
            }
            for (std::size_t index = 1; index < currentAnchors.size(); ++index) {
                currentAnchors[index] += currentAnchors[index - 1];
            }
            anchors.emplace_back(before.size(), after.size());
            std::size_t beforeStart = 0, afterStart = 0;
            for (const auto &[beforeEnd, afterEnd] : anchors) {
                if (afterEnd >= afterStart && beforeEnd > beforeStart &&
                    beforeEnd - beforeStart == afterEnd - afterStart &&
                    currentAnchors[afterEnd] == currentAnchors[afterStart]) {
                    bool unchanged = OrderedPayload(before, beforeStart, beforeEnd, after, afterStart, afterEnd);
                    std::vector<ReferenceOccurrencePair> occurrences;
                    for (std::size_t first = beforeStart, second = afterStart; first < beforeEnd; ++first, ++second) {
                        if ((originalUsed[first] && FirstObject(_pristine, before[first])) ||
                            (currentUsed[second] && FirstObject(*_effective, after[second])) || originalKnown[first] ||
                            !RegionPair(before[first], after[second], occurrences)) {
                            unchanged = false;
                            break;
                        }
                    }
                    if (unchanged &&
                        _evidence.ProveUnchangedRegion(_pristine.Value(), _effective->Value(), occurrences, true)) {
                        for (std::size_t first = beforeStart, second = afterStart; first < beforeEnd;
                             ++first, ++second) {
                            Pair(before[first], after[second], ReferenceEvidenceKind::MEMBERSHIP);
                            originalUsed[first] = currentUsed[second] = true;
                            correspondence[first] = second;
                        }
                    }
                }
                beforeStart = beforeEnd + 1;
                afterStart = afterEnd + 1;
            }
        }

        void Group(const std::vector<Member> &before, const std::vector<Member> &after, ReferenceEvidenceKind ownership,
                   bool ordered = false) {
            if (after.empty()) {
                for (const auto &member : before) {
                    Reject(member, ReferenceStatus::REMOVED, ownership, {});
                }
                return;
            }
            std::vector<bool> originalUsed(before.size(), false);
            std::vector<bool> currentUsed(after.size(), false);
            std::vector<bool> originalKnown;
            std::vector<std::size_t> correspondence(before.size(), NONE);
            Identities(before, after, originalUsed, currentUsed, originalKnown, correspondence);
            std::map<std::string, std::vector<std::size_t>> originalClasses;
            std::map<std::string, std::vector<std::size_t>> currentClasses;
            for (std::size_t member = 0; member < before.size(); ++member) {
                if (!originalUsed[member]) {
                    originalClasses[Class(_originalTokens, before[member])].push_back(member);
                }
            }
            for (std::size_t member = 0; member < after.size(); ++member) {
                if (!currentUsed[member]) {
                    currentClasses[Class(*_currentTokens, after[member])].push_back(member);
                }
            }
            for (const auto &[type, members] : originalClasses) {
                const auto found = currentClasses.find(type);
                if (members.size() != 1 || found == currentClasses.end() || found->second.size() != 1) {
                    continue;
                }
                const auto first = members.front();
                const auto second = found->second.front();
                if (!Allowed(before[first], after[second])) {
                    continue;
                }
                const bool equal = Shape(_originalTokens, before[first]) == Shape(*_currentTokens, after[second]) &&
                                   EqualShape(before[first], after[second]);
                Pair(before[first], after[second],
                     equal ? ReferenceEvidenceKind::STRUCTURE : ReferenceEvidenceKind::CLASS);
                originalUsed[first] = true;
                currentUsed[second] = true;
                if (Matched(before[first])) {
                    correspondence[first] = second;
                }
            }
            ExactGroups(before, after, originalUsed, currentUsed, originalKnown, correspondence, originalClasses,
                        currentClasses);
            if (ordered) {
                OrderedRegions(before, after, originalUsed, currentUsed, originalKnown, correspondence);
            }
            const bool exhausted = std::all_of(currentUsed.begin(), currentUsed.end(), [](bool used) { return used; });
            for (const auto &[type, members] : originalClasses) {
                std::vector<Member> candidates;
                const auto found = currentClasses.find(type);
                if (found != currentClasses.end()) {
                    for (const auto member : found->second) {
                        if (!currentUsed[member]) {
                            candidates.push_back(after[member]);
                        }
                    }
                }
                for (const auto member : members) {
                    if (originalUsed[member]) {
                        continue;
                    }
                    const auto status =
                        candidates.empty()
                            ? (exhausted || originalKnown[member] ? ReferenceStatus::REMOVED
                                                                  : ReferenceStatus::UNRESOLVED)
                            : (candidates.size() > 1 || members.size() > 1 ? ReferenceStatus::AMBIGUOUS
                                                                           : ReferenceStatus::UNRESOLVED);
                    Reject(before[member], status, ownership, candidates);
                }
            }
        }

        ValueStructure _pristine;
        std::optional<ValueStructure> _effective;
        const ReferenceEvidence &_evidence;
        ValueTokens _originalTokens;
        std::optional<ValueTokens> _currentTokens;
        mutable ValueTokens::Equalities _shapeEqualities;
        Matches _matches;
        std::map<ObjectIdentity, std::vector<ObjectIdentity>> _relatedTargets;
        std::map<std::string, std::size_t> _descendantRoles;
    };
};

}
