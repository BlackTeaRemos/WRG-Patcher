#pragma once

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace wrg::ndf::classification {

enum class Outcome { Gameplay, Presentation, Mixed, Unknown };
enum class Equivalence { Equivalent, Different, Unresolved };

struct Evidence {
    std::string objectClass;
    std::string propertyOwner;
    std::string propertyName;
    std::string reason;
    std::uint32_t objectIndex = UINT32_MAX;
    Outcome impact = Outcome::Unknown;
};

struct Report {
    friend struct DocumentEvidence;
    bool gameplay = false;
    bool presentation = false;
    bool unknown = false;
    std::vector<Evidence> evidence;
    std::size_t omittedEvidence = 0;
    std::uint64_t gameplayChanges = 0;
    std::uint64_t presentationChanges = 0;
    std::uint64_t unknownChanges = 0;

    Outcome Classification() const {
        if (unknown) {
            return Outcome::Unknown;
        }
        if (gameplay && presentation) {
            return Outcome::Mixed;
        }
        return gameplay ? Outcome::Gameplay : Outcome::Presentation;
    }

    bool PresentationOnly() const { return !gameplay && !unknown; }

    Equivalence Simulation() const {
        return _simulationUnresolved ? Equivalence::Unresolved
               : _simulationChanged  ? Equivalence::Different
                                     : Equivalence::Equivalent;
    }

    Equivalence Competitive() const {
        return _competitiveUnresolved ? Equivalence::Unresolved
               : _competitiveChanged  ? Equivalence::Different
                                      : Equivalence::Equivalent;
    }

    void Add(Outcome impact, std::string reason, std::uint32_t objectIndex = UINT32_MAX, std::string objectClass = {},
             std::string propertyOwner = {}, std::string propertyName = {}) {
        _simulationChanged |= impact == Outcome::Gameplay || impact == Outcome::Mixed;
        _competitiveChanged |= impact == Outcome::Gameplay || impact == Outcome::Mixed;
        _simulationUnresolved |= impact == Outcome::Unknown;
        _competitiveUnresolved |= impact == Outcome::Unknown;
        Record(impact, std::move(reason), objectIndex, std::move(objectClass), std::move(propertyOwner),
               std::move(propertyName));
    }

    void AddCompetitiveChange(std::string reason) {
        _competitiveChanged = true;
        Record(Outcome::Gameplay, std::move(reason));
    }

    void AddPresentationRisk(std::string reason) {
        _competitiveUnresolved = true;
        Record(Outcome::Unknown, std::move(reason));
    }

    void AddLocalPresentation(std::string reason) {
        _competitiveUnresolved = true;
        Record(Outcome::Presentation, std::move(reason));
    }

    void Merge(const Report &other) {
        gameplay |= other.gameplay;
        presentation |= other.presentation;
        unknown |= other.unknown;
        _simulationChanged |= other._simulationChanged;
        _competitiveChanged |= other._competitiveChanged;
        _simulationUnresolved |= other._simulationUnresolved;
        _competitiveUnresolved |= other._competitiveUnresolved;
        omittedEvidence += other.omittedEvidence;
        gameplayChanges += other.gameplayChanges;
        presentationChanges += other.presentationChanges;
        unknownChanges += other.unknownChanges;
        for (const auto &item : other.evidence) {
            if (evidence.size() < MAX_EVIDENCE) {
                evidence.push_back(item);
            } else {
                ++omittedEvidence;
            }
        }
    }

    void Complete() {
        if (!gameplay && !presentation && !unknown && evidence.empty()) {
            evidence.push_back({{}, {}, {}, "ndf.no-effective-difference/v1", UINT32_MAX, Outcome::Presentation});
        }
    }

    static const char *Name(Outcome value) {
        switch (value) {
        case Outcome::Gameplay:
            return "gameplay";
        case Outcome::Presentation:
            return "presentation";
        case Outcome::Mixed:
            return "mixed";
        case Outcome::Unknown:
            return "unknown";
        }
        return "unknown";
    }

private:
    static constexpr std::size_t MAX_EVIDENCE = 256;
    bool _simulationChanged = false;
    bool _competitiveChanged = false;
    bool _simulationUnresolved = false;
    bool _competitiveUnresolved = false;

    void Record(Outcome impact, std::string reason, std::uint32_t objectIndex = UINT32_MAX,
                std::string objectClass = {}, std::string propertyOwner = {}, std::string propertyName = {}) {
        gameplay |= impact == Outcome::Gameplay || impact == Outcome::Mixed;
        presentation |= impact == Outcome::Presentation || impact == Outcome::Mixed;
        unknown |= impact == Outcome::Unknown;
        gameplayChanges += impact == Outcome::Gameplay || impact == Outcome::Mixed;
        presentationChanges += impact == Outcome::Presentation || impact == Outcome::Mixed;
        unknownChanges += impact == Outcome::Unknown;
        if (evidence.size() < MAX_EVIDENCE) {
            evidence.push_back({std::move(objectClass), std::move(propertyOwner), std::move(propertyName),
                                std::move(reason), objectIndex, impact});
        } else {
            ++omittedEvidence;
        }
    }
};

struct ReportPair {
    Report report;
    Report strictReport;

    void Add(Outcome impact, std::string reason, std::uint32_t objectIndex = UINT32_MAX, std::string objectClass = {},
             std::string propertyOwner = {}, std::string propertyName = {}) {
        report.Add(impact, reason, objectIndex, objectClass, propertyOwner, propertyName);
        strictReport.Add(impact, std::move(reason), objectIndex, std::move(objectClass), std::move(propertyOwner),
                         std::move(propertyName));
    }

    void Complete() {
        report.Complete();
        strictReport.Complete();
    }

    void Merge(const Report &other) {
        report.Merge(other);
        strictReport.Merge(other);
    }
};

}
