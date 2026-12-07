#pragma once

#include "Report.h"
#include "../composition/model/Document.h"
#include <algorithm>
#include <array>
#include <iterator>
#include <string_view>

namespace wrg::ndf::classification {

class PropertyRules final {
public:
    static constexpr std::uint32_t UNIT_LABEL = 1;
    static constexpr std::uint32_t COMPANY_LABEL = 2;

    static std::uint32_t Label(const std::string &objectClass, const composition::LayerDelta::Property &key) {
        if (objectClass != key.first) {
            return 0;
        }
        if (objectClass == "TUniteAuSolDescriptor" && key.second == "NameInMenuToken") {
            return UNIT_LABEL;
        }
        if (objectClass == "TWargameLabelModuleDescriptor" && key.second == "CompanyName") {
            return COMPANY_LABEL;
        }
        return 0;
    }

    static bool LabelValue(const composition::PortableValue &value) {
        return value.type == 0x1d && value.bytes.size() == 8 && value.relocations.empty();
    }

    static bool Neutral(const std::string &objectClass, const composition::LayerDelta::Property &key,
                        const composition::PortableValue &value, std::uint32_t blockedLabels = 0) {
        const auto label = Label(objectClass, key);
        return label && !(blockedLabels & label) && LabelValue(value);
    }

    static std::uint32_t Dependencies(const composition::Document &document, bool emitted = false) {
        std::uint32_t result = 0;
        if (!emitted) {
            for (const auto &[index, name] : document.originalImports) {
                if (!name.empty()) {
                    if (name.back() == "NameInMenuToken") {
                        result |= UNIT_LABEL;
                    }
                    if (name.back() == "CompanyName") {
                        result |= COMPANY_LABEL;
                    }
                    if (result == (UNIT_LABEL | COMPANY_LABEL)) {
                        return result;
                    }
                }
            }
        }
        for (const auto &[identity, object] : document.objects) {
            for (const auto &[key, value] : object.properties) {
                for (const auto &relocation : value.relocations) {
                    if (const auto *name = std::get_if<composition::PortableValue::Name>(&relocation.target);
                        name && !name->empty()) {
                        if (name->back() == "NameInMenuToken") {
                            result |= UNIT_LABEL;
                        }
                        if (name->back() == "CompanyName") {
                            result |= COMPANY_LABEL;
                        }
                        if (result == (UNIT_LABEL | COMPANY_LABEL)) {
                            return result;
                        }
                    }
                }
            }
        }
        std::set<composition::ObjectIdentity> visited;
        std::vector<composition::ObjectIdentity> pending;
        for (const auto &[name, target] : document.exports) {
            pending.push_back(target);
        }
        while (!pending.empty()) {
            const auto identity = std::move(pending.back());
            pending.pop_back();
            if (!visited.insert(identity).second) {
                continue;
            }
            const auto found = document.objects.find(identity);
            if (found == document.objects.end()) {
                return UNIT_LABEL | COMPANY_LABEL;
            }
            for (const auto &[key, value] : found->second.properties) {
                result |= Label(found->second.className, key);
                if (result == (UNIT_LABEL | COMPANY_LABEL)) {
                    return result;
                }
                for (const auto &relocation : value.relocations) {
                    if (const auto *target = std::get_if<composition::ObjectIdentity>(&relocation.target)) {
                        pending.push_back(*target);
                    }
                }
            }
        }
        return result;
    }

    static bool Gameplay(const std::string &objectClass, const composition::LayerDelta::Property &key) {
        if (objectClass != key.first) {
            return false;
        }
        if (objectClass == "TAmmunition") {
            constexpr std::string_view names[]{"Guidance",
                                               "IsFireAndForget",
                                               "MissileDescriptor",
                                               "MissileTimeBetweenCorrections",
                                               "TirIndirect",
                                               "TirReflexe",
                                               "InterdireTirReflexe",
                                               "HitRollRule",
                                               "TempsDeVisee",
                                               "EfficaciteSelonPortee",
                                               "Arme",
                                               "RadiusSplashPhysicalDamages",
                                               "PhysicalDamages",
                                               "Puissance",
                                               "RadiusSplashSuppressDamages",
                                               "RayonPinned",
                                               "SuppressDamages",
                                               "AffecteParNombre",
                                               "FireDescriptor",
                                               "FireTriggeringProbability",
                                               "IgnoreInflammabilityConditions",
                                               "SmokeDescriptor",
                                               "NoiseDissimulationMalus",
                                               "PorteeMaximale",
                                               "PorteeMinimale",
                                               "PorteeMaximaleTBA",
                                               "PorteeMinimaleTBA",
                                               "PorteeMaximaleHA",
                                               "PorteeMinimaleHA",
                                               "PorteeMaximaleBateaux",
                                               "PorteeMinimaleBateaux",
                                               "PorteeMaximaleProjectile",
                                               "PorteeMinimaleProjectile",
                                               "AngleDispersion",
                                               "DispersionAtMinRange",
                                               "DispersionAtMaxRange",
                                               "RandomDispersion",
                                               "CorrectedShotDispersionMultiplier",
                                               "NbTirParSalves",
                                               "NbrProjectilesSimultanes",
                                               "TempsEntreDeuxSalves",
                                               "TempsEntreDeuxTirs",
                                               "SupplyCost"};
            return Contains(names, key.second);
        }
        if (objectClass == "TScannerConfigurationDescriptor") {
            constexpr std::string_view names[]{
                "DetectionTBA",    "PorteeVision",    "OpticalStrengthAltitude", "UnitType",
                "OpticalStrength", "PorteeVisionTBA", "OpticalStrengthAntiradar"};
            return Contains(names, key.second);
        }
        if (objectClass == "TModernWarfareDamageModuleDescriptor") {
            constexpr std::string_view names[]{"MaxDamages", "CommonDamageDescriptor", "IsTargetableAsBoat"};
            return Contains(names, key.second);
        }
        if (objectClass == "TTypeUnitModuleDescriptor") {
            constexpr std::string_view names[]{"MotherCountry", "TypeUnitValue"};
            return Contains(names, key.second);
        }
        if (objectClass == "TUniteAuSolDescriptor") {
            constexpr std::string_view names[]{"Modules", "MotherCountry", "Nationalite"};
            return Contains(names, key.second);
        }
        return false;
    }

    static Outcome Impact(const std::string &objectClass, const composition::LayerDelta::Property &key,
                          const composition::PortableValue *before, const composition::PortableValue *after,
                          std::uint32_t blockedLabels = 0) {
        if (!before || !after) {
            return Outcome::Unknown;
        }
        if (Neutral(objectClass, key, *before, blockedLabels) && Neutral(objectClass, key, *after, blockedLabels)) {
            return Outcome::Presentation;
        }
        return Gameplay(objectClass, key) ? Outcome::Gameplay : Outcome::Unknown;
    }

    static const char *Reason(Outcome impact, const std::string &objectClass,
                              const composition::LayerDelta::Property &key, std::uint32_t blockedLabels) {
        if (impact == Outcome::Presentation) {
            return "ndf.label-token/v1";
        }
        if (impact == Outcome::Gameplay) {
            return "ndf.gameplay-property/v1";
        }
        if (Label(objectClass, key) & blockedLabels) {
            return "ndf.label-shared-consumer/v1";
        }
        return "ndf.unresolved-property/v1";
    }

private:
    template <std::size_t Size> static bool Contains(const std::string_view (&names)[Size], const std::string &name) {
        return std::find(std::begin(names), std::end(names), name) != std::end(names);
    }
};

}
