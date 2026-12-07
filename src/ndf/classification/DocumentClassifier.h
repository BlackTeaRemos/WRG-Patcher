#pragma once

#include "GraphEquivalence.h"
#include "../composition/model/LayerComposer.h"

namespace wrg::ndf::classification {

class DocumentClassifier final {
public:
    static Report Compare(const composition::Document *pristine, const composition::Document &effective,
                          std::uint32_t blockedLabels = 0) {
        if (!pristine) {
            Report report;
            report.Add(Outcome::Unknown, "ndf.document-created/v1");
            return report;
        }
        const auto after = DocumentProjection::Analyze(effective);
        if (pristine == &effective) {
            return Compare(pristine, &after, effective, after, blockedLabels).report;
        }
        const auto before = DocumentProjection::Analyze(*pristine);
        return Compare(pristine, &before, effective, after, blockedLabels).report;
    }

    static ReportPair Compare(const composition::Document *pristine, const DocumentProjection::Analysis *beforeAnalysis,
                              const composition::Document &effective, const DocumentProjection::Analysis &afterAnalysis,
                              std::uint32_t blockedLabels = 0) {
        ReportPair report;
        if (!pristine) {
            report.Add(Outcome::Unknown, "ndf.document-created/v1");
            return report;
        }
        if (!beforeAnalysis) {
            throw std::runtime_error("Missing pristine classification analysis");
        }
        if (pristine == &effective && beforeAnalysis == &afterAnalysis) {
            report.Complete();
            return report;
        }
        blockedLabels |= beforeAnalysis->dependencies | afterAnalysis.dependencies;
        const auto graph = GraphEquivalence::Compare(*pristine, effective, beforeAnalysis->imports,
                                                     afterAnalysis.imports, blockedLabels);
        if (graph && !*graph) {
            if (beforeAnalysis->strictGameplay != afterAnalysis.strictGameplay) {
                report.report.AddLocalPresentation("ndf.descriptor-graph-equivalent/v3");
                report.strictReport = report.report;
            }
            report.Complete();
            return report;
        }
        const auto &beforeIds = beforeAnalysis->ordinals;
        const auto &afterIds = afterAnalysis.ordinals;
        if (beforeAnalysis->imports != afterAnalysis.imports) {
            report.Add(Outcome::Unknown, "ndf.import-change/v2");
        }
        if (beforeAnalysis->structure != afterAnalysis.structure) {
            report.Add(Outcome::Unknown, "ndf.document-structure/v1");
        }
        auto before = pristine->objects.begin();
        auto after = effective.objects.begin();
        std::uint32_t index = 0;
        for (; before != pristine->objects.end() && after != effective.objects.end(); ++before, ++after, ++index) {
            if (before->second.className != after->second.className) {
                report.Add(Outcome::Unknown, "ndf.object-class/v1", index, after->second.className);
                continue;
            }
            CompareProperties(report, index, before->second, after->second, beforeIds, afterIds, blockedLabels);
        }
        for (; before != pristine->objects.end(); ++before, ++index) {
            report.Add(Outcome::Unknown, "ndf.object-removed/v1", index, before->second.className);
        }
        for (; after != effective.objects.end(); ++after, ++index) {
            report.Add(Outcome::Unknown, "ndf.object-added/v1", index, after->second.className);
        }
        report.Complete();
        if (graph && !report.report.PresentationOnly()) {
            report.report = LocalGraph();
        }
        return report;
    }

    static Report InspectLayer(const composition::Document *pristine, const composition::LayerDelta &layer,
                               std::uint32_t blockedLabels = 0) {
        return InspectLayer(pristine, pristine && !layer.creation ? LabelDependencies(*pristine) : 0, layer,
                            blockedLabels)
            .report;
    }

    static ReportPair InspectLayer(const composition::Document *pristine, std::uint32_t dependencies,
                                   const composition::LayerDelta &layer, std::uint32_t blockedLabels = 0) {
        ReportPair report;
        if (!pristine || layer.creation) {
            report.Add(Outcome::Unknown, "ndf.document-created/v1");
            return report;
        }
        blockedLabels |= dependencies;
        for (const auto &[identity, change] : layer.objects) {
            for (const auto &[key, edit] : change.properties) {
                blockedLabels |= EditDependencies(edit);
            }
        }
        for (const auto &name : layer.classes) {
            if (!pristine->classes.contains(name)) {
                report.Add(Outcome::Unknown, "ndf.class-added/v1", UINT32_MAX, name);
            }
        }
        for (const auto &key : layer.properties) {
            if (!pristine->properties.contains(key)) {
                report.Add(Outcome::Unknown, "ndf.property-declared/v1", UINT32_MAX, {}, key.first, key.second);
            }
        }
        for (const auto &[name, target] : layer.exports) {
            const auto old = pristine->exports.find(name);
            if (target ? old == pristine->exports.end() || old->second != *target : old != pristine->exports.end()) {
                report.Add(Outcome::Unknown, "ndf.export-changed/v1");
            }
        }
        for (const auto &[identity, present] : layer.topology) {
            if (present != pristine->topology.contains(identity)) {
                report.Add(Outcome::Unknown, "ndf.root-changed/v1", identity.origin);
            }
        }
        for (const auto &[identity, change] : layer.objects) {
            auto found = pristine->objects.find(identity);
            if ((layer.format == 1 && identity.kind != composition::ObjectIdentity::Kind::VANILLA) ||
                found == pristine->objects.end() || change.deleted || found->second.className != change.className) {
                report.Add(Outcome::Unknown, "ndf.object-structure/v1", identity.origin, change.className);
                continue;
            }
            for (const auto &[key, edit] : change.properties) {
                const auto old = found->second.properties.find(key);
                const auto *before = old == found->second.properties.end() ? nullptr : &old->second;
                try {
                    const auto after = composition::ValueComposer::Apply(before, before, edit);
                    if ((!before && !after) || (before && after && *before == *after)) {
                        continue;
                    }
                    CompareProperty(report, identity.origin, change.className, key, before, after ? &*after : nullptr,
                                    blockedLabels);
                } catch (const std::exception &) {
                    report.Add(Outcome::Unknown, "ndf.unresolved-edit/v1", identity.origin, change.className, key.first,
                               key.second);
                }
            }
        }
        report.Complete();
        if (!report.report.PresentationOnly() || !report.strictReport.PresentationOnly()) {
            try {
                const auto effective = layer.format == 2
                                           ? composition::LayerComposer::ComposeDependent(pristine, layer)
                                           : composition::LayerComposer::Compose(pristine, layer.baseline,
                                                 std::span<const composition::LayerDelta>(&layer, 1));
                const auto graph = GraphEquivalence::Compare(
                    *pristine, effective, DocumentProjection::Imports(*pristine, false),
                    DocumentProjection::Imports(effective, true),
                    blockedLabels | PropertyRules::Dependencies(effective, true));
                if (graph) {
                    if (!report.report.PresentationOnly()) {
                        report.report = LocalGraph();
                    }
                    if (!*graph && !report.strictReport.PresentationOnly()) {
                        report.strictReport = LocalGraph();
                    }
                }
            } catch (const std::exception &) {
            }
        }
        return report;
    }

    static std::uint32_t LabelDependencies(const composition::Document &document) {
        return PropertyRules::Dependencies(document);
    }

private:
    static Report LocalGraph() {
        Report report;
        report.AddLocalPresentation("ndf.descriptor-graph-equivalent/v3");
        return report;
    }

    static std::uint32_t ValueDependencies(const composition::PortableValue &value) {
        std::uint32_t result = 0;
        for (const auto &relocation : value.relocations) {
            if (const auto *name = std::get_if<composition::PortableValue::Name>(&relocation.target);
                name && !name->empty()) {
                if (name->back() == "NameInMenuToken") {
                    result |= PropertyRules::UNIT_LABEL;
                }
                if (name->back() == "CompanyName") {
                    result |= PropertyRules::COMPANY_LABEL;
                }
            }
        }
        return result;
    }

    static std::uint32_t EditDependencies(const composition::ValueChange &change, unsigned depth = 0) {
        if (depth > 128) {
            return PropertyRules::UNIT_LABEL | PropertyRules::COMPANY_LABEL;
        }
        auto result = ValueDependencies(change.replacement);
        for (const auto &[key, edit] : change.entries) {
            result |= ValueDependencies(key);
            result |=
                edit ? EditDependencies(*edit, depth + 1) : PropertyRules::UNIT_LABEL | PropertyRules::COMPANY_LABEL;
        }
        return result;
    }

    static void CompareProperty(ReportPair &reports, std::uint32_t index, const std::string &objectClass,
                                const composition::LayerDelta::Property &key, const composition::PortableValue *before,
                                const composition::PortableValue *after, std::uint32_t blockedLabels) {
        const auto impact = PropertyRules::Impact(objectClass, key, before, after, blockedLabels);
        reports.report.Add(impact, PropertyRules::Reason(impact, objectClass, key, blockedLabels), index, objectClass,
                           key.first, key.second);
        constexpr auto STRICT_LABELS = PropertyRules::UNIT_LABEL | PropertyRules::COMPANY_LABEL;
        const auto strict = PropertyRules::Impact(objectClass, key, before, after, blockedLabels | STRICT_LABELS);
        reports.strictReport.Add(strict, PropertyRules::Reason(strict, objectClass, key, blockedLabels | STRICT_LABELS),
                                 index, objectClass, key.first, key.second);
    }

    static void CompareProperties(ReportPair &report, std::uint32_t index, const composition::Document::Object &before,
                                  const composition::Document::Object &after,
                                  const DocumentProjection::Ordinals &beforeIds,
                                  const DocumentProjection::Ordinals &afterIds, std::uint32_t blockedLabels) {
        auto left = before.properties.begin();
        auto right = after.properties.begin();
        while (left != before.properties.end() || right != after.properties.end()) {
            if (right == after.properties.end() || (left != before.properties.end() && left->first < right->first)) {
                report.Add(Outcome::Unknown, "ndf.property-removed/v1", index, before.className, left->first.first,
                           left->first.second);
                ++left;
            } else if (left == before.properties.end() || right->first < left->first) {
                report.Add(Outcome::Unknown, "ndf.property-added/v1", index, after.className, right->first.first,
                           right->first.second);
                ++right;
            } else {
                if (!DocumentProjection::EqualValue(left->second, right->second, beforeIds, afterIds)) {
                    CompareProperty(report, index, after.className, right->first, &left->second, &right->second,
                                    blockedLabels);
                }
                ++left;
                ++right;
            }
        }
    }
};

}
