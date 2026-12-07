#pragma once

#include "DocumentClassifier.h"
#include "DocumentEvidence.h"
#include "NativeResourceRules.h"
#include "TextureRules.h"
#include "../diagnostics/PreparationMetrics.h"
#include "PublicationClaim.h"
#include "../composition/wire/ByteWriter.h"
#include "../../extensions/trust/Sha256.h"
#include <optional>
#include <sstream>
#include <filesystem>
#include <memory>
#include <cwctype>

namespace wrg::ndf::classification {

class ContentClassification final {
public:
    using Digest = std::array<std::uint8_t, 32>;

    void Anchor(unsigned int revision, const Digest &primary) {
        Mutable();
        composition::ByteWriter writer;
        writer.RawText(std::string_view("WGRD-PRISTINE-ANCHOR\0", 21));
        writer.Word(1);
        writer.Word(revision);
        writer.Bytes(primary);
        _anchor = Sha256::Digest(std::move(writer).Finish());
        _boundaryReasons.insert("stock-auxiliary-content-requires-pristine-install-verification");
    }

    void MountIdentity(std::string identity) {
        Mutable();
        _mountIdentity = std::move(identity);
    }

    void RegisterMod(std::wstring name, std::wstring directory, const PublicationClaim &claim) {
        Mutable();
        const auto key = wrg::mods::MetadataFile::Utf8(name.c_str());
        auto &mod = _mods[key];
        mod.directory = std::move(directory);
        mod.claim = claim;
    }

    void RegisterAlias(const std::string &identity, const std::wstring &name) {
        Mutable();
        _aliases[identity] = wrg::mods::MetadataFile::Utf8(name.c_str());
    }

    void Input(const std::wstring &path, const Digest &digest) {
        Mutable();
        const auto normalized = NormalizePath(path);
        if (normalized.ends_with(L"\\mod.json") || normalized.ends_with(L"\\wrd_mod.json")) {
            return;
        }
        _inputs[normalized] = LayerPath::Lower(Sha256::Hex(digest));
    }

    void Retain(std::shared_ptr<const void> lease) {
        Mutable();
        if (lease) {
            _leases.push_back(std::move(lease));
        }
    }

    void Unresolved(std::string reason) {
        Mutable();
        _unresolved = true;
        _boundaryReasons.insert(std::move(reason));
    }

    static DocumentEvidence
    AnalyzeDocument(const composition::Document *pristine, const composition::Document *baseline,
                    const composition::Document &effective, const std::vector<composition::LayerDelta> &layers,
                    bool exactTopology = true, const std::string &member = {}, bool emitted = false) {
        PreparationMetrics::Scope metric(L"classification");
        DocumentEvidence evidence;
        evidence.exactTopology = exactTopology;
        try {
            const auto after = DocumentProjection::Analyze(effective, emitted);
            std::optional<DocumentProjection::Analysis> beforeStorage;
            const auto *before = !emitted && pristine == &effective ? &after : nullptr;
            if (pristine && !before) {
                beforeStorage = DocumentProjection::Analyze(*pristine);
                before = &*beforeStorage;
            }
            evidence.dependencies = after.dependencies | (before ? before->dependencies : 0);
            const auto topology =
                exactTopology ? Report{} : Unknown("ndf.original-root-order-or-multiplicity-unresolved");
            auto report = DocumentClassifier::Compare(pristine, before, effective, after);
            report.Merge(topology);
            evidence.report = std::move(report.report);
            evidence.strictReport = std::move(report.strictReport);
            evidence.value = after.gameplay;
            evidence.strictValue = after.strictGameplay;
            if (before) {
                evidence.pristine = before->gameplay;
                evidence.strictPristine = before->strictGameplay;
            }
            if (baseline) {
                if (baseline == pristine) {
                    evidence.baseline = DocumentClassifier::Compare(pristine, before, *baseline, *before);
                } else if (baseline == &effective) {
                    evidence.baseline = DocumentClassifier::Compare(pristine, before, *baseline, after);
                } else {
                    const auto baselineAnalysis = DocumentProjection::Analyze(*baseline);
                    evidence.baseline = DocumentClassifier::Compare(pristine, before, *baseline, baselineAnalysis);
                }
                evidence.baseline->Merge(topology);
            }
            evidence.layers.reserve(layers.size());
            for (const auto &layer : layers) {
                auto inspected = layers.size() == 1 && baseline == pristine
                                     ? ReportPair{evidence.report, evidence.strictReport}
                                     : DocumentClassifier::InspectLayer(
                                           pristine, before ? before->dependencies : 0, layer);
                if (layers.size() != 1 || baseline != pristine) {
                    inspected.Merge(topology);
                }
                evidence.layers.push_back(
                    {layer.modId, std::move(inspected.report), std::move(inspected.strictReport)});
            }
            if (exactTopology && TextureRules::Path(member) && (!pristine || TextureRules::Document(*pristine))) {
                if (TextureRules::Document(effective) &&
                    (!pristine || TextureRules::SameTemplate(*pristine, effective))) {
                    const auto texture = evidence.strictPristine == evidence.strictValue
                                             ? Report{}
                                             : LocalPresentation("ndf.unit-texture-document/v2");
                    evidence.report = evidence.strictReport = texture;
                }
                if (baseline && TextureRules::Document(*baseline) &&
                    (!pristine || TextureRules::SameTemplate(*pristine, *baseline)) && evidence.baseline &&
                    (evidence.baseline->report.gameplay || evidence.baseline->report.presentation ||
                     evidence.baseline->report.unknown)) {
                    const auto texture = LocalPresentation("ndf.unit-texture-document/v2");
                    evidence.baseline = ReportPair{texture, texture};
                }
                for (std::size_t index = 0; index < layers.size(); ++index) {
                    auto &inspected = evidence.layers[index];
                    if (TextureRules::Layer(pristine, layers[index]) &&
                        (inspected.report.gameplay || inspected.report.presentation || inspected.report.unknown)) {
                        inspected.report = inspected.strictReport = LocalPresentation("ndf.unit-texture-document/v2");
                    }
                }
            }
        } catch (const std::exception &) {
            evidence = DocumentEvidence{};
            evidence.exactTopology = exactTopology;
            evidence.projectionResolved = false;
            evidence.dependencies = 3;
            evidence.report = evidence.strictReport = Unknown("ndf.semantic-projection-unresolved");
            if (baseline) {
                evidence.baseline = ReportPair{evidence.report, evidence.strictReport};
            }
            for (const auto &layer : layers) {
                evidence.layers.push_back({layer.modId, evidence.report, evidence.strictReport});
            }
        }
        return evidence;
    }

    void Document(const std::string &family, const std::string &member, const DocumentEvidence &evidence,
                  const std::string &baselineOwner = {}) {
        Mutable();
        if (!evidence.exactTopology) {
            Unresolved("ndf.original-root-order-or-multiplicity-unresolved");
        }
        if (!evidence.projectionResolved) {
            Unresolved("ndf.semantic-projection-unresolved");
        }
        _dependencies |= evidence.dependencies;
        Entry entry;
        entry.kind = 0;
        entry.pristine = evidence.pristine;
        entry.value = evidence.value;
        entry.strictPristine = evidence.strictPristine;
        entry.strictValue = evidence.strictValue;
        entry.report = evidence.report;
        entry.strictReport = evidence.strictReport;
        _entries.insert_or_assign(Key(family, member), std::move(entry));
        if (!baselineOwner.empty() && evidence.baseline) {
            auto &mod = _mods[baselineOwner];
            mod.report.Merge(evidence.baseline->report);
            mod.strictReport.Merge(evidence.baseline->strictReport);
        }
        for (const auto &layer : evidence.layers) {
            const auto alias = _aliases.find(layer.modId);
            auto &mod = _mods[alias == _aliases.end() ? layer.modId : alias->second];
            mod.report.Merge(layer.report);
            mod.strictReport.Merge(layer.strictReport);
        }
    }

    void Document(const std::string &family, const std::string &member, const composition::Document *pristine,
                  const composition::Document *baseline, const composition::Document &effective,
                  const std::vector<composition::LayerDelta> &layers, const std::string &baselineOwner,
                  bool exactTopology = true, bool emitted = false) {
        Mutable();
        Document(family, member, AnalyzeDocument(pristine, baseline, effective, layers, exactTopology, member, emitted),
                 baselineOwner);
    }

    void Member(const std::string &family, const std::string &member, std::optional<Digest> pristine,
                std::optional<Digest> effective, Report report, const std::string &owner = {}) {
        Mutable();
        if (pristine == effective) {
            report = {};
        }
        Entry entry;
        entry.kind = 1;
        entry.pristine = entry.strictPristine = pristine;
        entry.value = entry.strictValue = effective;
        entry.report = entry.strictReport = report;
        _entries.insert_or_assign(Key(family, member), std::move(entry));
        ModEvidence(owner, report);
    }

    void ModEvidence(const std::string &owner, const Report &report) {
        Mutable();
        if (!owner.empty()) {
            auto &mod = _mods[owner];
            mod.report.Merge(report);
            mod.strictReport.Merge(report);
        }
    }

    void Extension(const std::wstring &directory, const std::string &hash) {
        Mutable();
        const auto normalized = LayerPath::Lower(hash);
        if (normalized.size() != 64 || normalized.find_first_not_of("0123456789abcdef") != std::string::npos) {
            throw std::runtime_error("Invalid verified extension digest");
        }
        Digest digest{};
        constexpr std::string_view HEX = "0123456789abcdef";
        for (std::size_t index = 0; index < digest.size(); ++index) {
            digest[index] =
                static_cast<std::uint8_t>((HEX.find(normalized[index * 2]) << 4) | HEX.find(normalized[index * 2 + 1]));
        }
        Unresolved("native.extension-input-closure-unresolved");
        _dependencies |= 3;
        const auto owner = wrg::mods::MetadataFile::Utf8(std::filesystem::path(directory).filename().c_str());
        Member("@runtime", "blacktearemos_extensions.dll", std::nullopt, digest,
               Unknown("native.extension-semantics-unresolved"), owner);
        const auto mod = _mods.find(owner);
        const auto path = mod == _mods.end() ? directory : mod->second.directory;
        _inputs[NormalizePath(path + L"\\blacktearemos_extensions.dll")] = normalized;
    }

    static Report Unknown(const std::string &reason) {
        Report report;
        report.Add(Outcome::Unknown, reason);
        return report;
    }

    static Report LocalPresentation(const std::string &reason) {
        Report report;
        report.AddLocalPresentation(reason);
        return report;
    }

    static Report ClassifyMember(const std::string &member, const std::vector<std::uint8_t> *pristine,
                                 const std::vector<std::uint8_t> *effective) {
        const auto *before = pristine ? NativeResourceRules::Inspect(member, *pristine) : nullptr;
        const auto *after = effective ? NativeResourceRules::Inspect(member, *effective) : nullptr;
        if ((pristine && !before) || (effective && !after) || (!pristine && !effective)) {
            return Unknown("archive.member-semantics-unresolved");
        }
        return LocalPresentation(after ? after : before);
    }

    static Report Gameplay(const std::string &reason) {
        Report report;
        report.Add(Outcome::Gameplay, reason);
        return report;
    }

    static Report ClassifyInterface(std::span<const std::uint8_t> bytes) {
        composition::ByteReader reader(bytes);
        reader.Read(48);
        Report report;
        if (reader.Word() != 0) {
            report.AddCompetitiveChange("native.interface-actions");
        } else {
            report.AddPresentationRisk("native.interface-information-neutrality-unresolved");
        }
        return report;
    }

    void Nation(const std::string &code, const std::string &source, const std::wstring &owner) {
        Mutable();
        _nations.insert_or_assign(code, source);
        _mods[wrg::mods::MetadataFile::Utf8(owner.c_str())].unboundDeclarations = true;
        ModEvidence(wrg::mods::MetadataFile::Utf8(owner.c_str()), Gameplay("native.nation-availability"));
    }

    void Seal() {
        Mutable();
        if (!_nations.empty()) {
            composition::ByteWriter nations;
            nations.Text("wrg.nations.v2");
            nations.Word(composition::ByteWriter::Size(_nations.size()));
            for (const auto &[code, source] : _nations) {
                nations.Text(code);
                nations.Text(source);
            }
            Member("@runtime", "nations", std::nullopt, Sha256::Digest(std::move(nations).Finish()),
                   Gameplay("native.nation-availability"));
        }
        const bool strict = _dependencies != 0;
        Report report;
        composition::ByteWriter writer;
        writer.RawText(std::string_view("WGRD-GAMEPLAY-STACK\0", 20));
        writer.Word(2);
        if (_anchor) {
            writer.Bytes(*_anchor);
        }
        std::uint32_t changed = 0;
        for (const auto &[key, entry] : _entries) {
            const auto &baseline = strict ? entry.strictPristine : entry.pristine;
            const auto &effective = strict ? entry.strictValue : entry.value;
            const auto &evidence = strict ? entry.strictReport : entry.report;
            report.Merge(evidence);
            changed += !evidence.PresentationOnly() && baseline != effective ? 1 : 0;
        }
        writer.Word(changed);
        for (const auto &[key, entry] : _entries) {
            const auto &baseline = strict ? entry.strictPristine : entry.pristine;
            const auto &effective = strict ? entry.strictValue : entry.value;
            const auto &evidence = strict ? entry.strictReport : entry.report;
            if (baseline == effective || evidence.PresentationOnly()) {
                continue;
            }
            writer.Text(key.first);
            writer.Text(key.second);
            const std::array<std::uint8_t, 2> flags{entry.kind, static_cast<std::uint8_t>(effective.has_value())};
            writer.Bytes(flags);
            if (effective) {
                writer.Bytes(*effective);
            }
        }
        if (_unresolved) {
            report.Merge(Unknown("admission.coverage-unresolved"));
        }
        if (_anchor && !_unresolved) {
            _gameplayIdentity = LayerPath::Lower(Sha256::Hex(Sha256::Digest(std::move(writer).Finish())));
        }
        _report = std::move(report);
        _stockEquivalent = _anchor.has_value() && !_unresolved && _report.PresentationOnly() &&
                           _report.Simulation() == Equivalence::Equivalent;
        std::ostringstream json;
        json << "{\"schema\":1,\"policy\":\"wgrd-gameplay-v3\",\"result\":" << Quote(Name(_report.Classification()))
             << ",\"simulation\":"
             << Quote(_report.Simulation() == Equivalence::Unresolved  ? "unresolved"
                      : _report.Simulation() == Equivalence::Different ? "changed"
                                                                       : "equivalent")
             << ",\"competitive\":"
             << Quote(_report.Competitive() == Equivalence::Unresolved  ? "unresolved"
                      : _report.Competitive() == Equivalence::Different ? "changed"
                                                                        : "neutral")
             << ",\"gameplayIdentity\":" << (_gameplayIdentity.empty() ? "null" : Quote(_gameplayIdentity))
             << ",\"identityScope\":"
             << Quote(_gameplayIdentity.empty() ? "unresolved" : "pristine-anchored-effective-content")
             << ",\"mountIdentity\":" << (_mountIdentity.empty() ? "null" : Quote(_mountIdentity))
             << ",\"nativeCompatibility\":\"unresolved\",\"changeCounts\":{\"gameplay\":" << _report.gameplayChanges
             << ",\"presentation\":" << _report.presentationChanges << ",\"unknown\":" << _report.unknownChanges
             << "},\"omittedEvidence\":" << _report.omittedEvidence << ",\"evidence\":";
        EvidenceJson(json, _report);
        json << ",\"unresolvedBoundaries\":[";
        bool first = true;
        for (const auto &reason : _boundaryReasons) {
            if (!first) {
                json << ',';
            }
            first = false;
            json << Quote(reason);
        }
        json << "],\"members\":[";
        first = true;
        for (const auto &[key, entry] : _entries) {
            const auto &evidence = strict ? entry.strictReport : entry.report;
            const auto &before = strict ? entry.strictPristine : entry.pristine;
            const auto &after = strict ? entry.strictValue : entry.value;
            if (before == after && !evidence.presentation && !evidence.unknown && !evidence.gameplay) {
                continue;
            }
            if (!first) {
                json << ',';
            }
            first = false;
            json << "{\"family\":" << Quote(key.first) << ",\"member\":" << Quote(key.second)
                 << ",\"result\":" << Quote(Name(evidence.Classification())) << ",\"evidence\":";
            EvidenceJson(json, evidence);
            json << '}';
        }
        json << "],\"mods\":[";
        first = true;
        for (const auto &[name, mod] : _mods) {
            if (!first) {
                json << ',';
            }
            first = false;
            const auto &evidence = strict ? mod.strictReport : mod.report;
            bool bound = mod.claim.Valid() && !mod.unboundDeclarations;
            const auto prefix = NormalizePath(mod.directory + L"\\");
            std::size_t admitted = 0;
            for (const auto &[path, digest] : _inputs) {
                if (!path.starts_with(prefix)) {
                    continue;
                }
                ++admitted;
                const auto relative = LayerPath::Lower(
                    LayerPath::Relative(wrg::mods::MetadataFile::Utf8(path.substr(prefix.size()).c_str())));
                const auto expected = mod.claim.Inputs().find(relative);
                bound &= expected != mod.claim.Inputs().end() && expected->second == digest;
            }
            bound &= admitted == mod.claim.Inputs().size();
            const bool matches = mod.claim.Result() == Name(evidence.Classification());
            const auto status = !mod.claim.Present()    ? "absent"
                                : !mod.claim.Valid()    ? "unsupported"
                                : !matches              ? "rejected"
                                : !bound || _unresolved ? "unverified"
                                                        : "verified";
            json << "{\"name\":" << Quote(name) << ",\"result\":" << Quote(Name(evidence.Classification()))
                 << ",\"publicationClaim\":" << Quote(status) << ",\"evidence\":";
            EvidenceJson(json, evidence);
            json << '}';
        }
        json << "]}";
        _json = json.str();
        _summary = std::string("result=") + Name(_report.Classification()) +
                   " gameplayIdentity=" + (_gameplayIdentity.empty() ? "unresolved" : _gameplayIdentity) +
                   " stockEquivalent=" + (_stockEquivalent ? "true" : "false") + " nativeCompatibility=unresolved";
        _sealed = true;
    }

    const std::string &Json() const {
        if (!_sealed) {
            throw std::runtime_error("Classification admission is incomplete");
        }
        return _json;
    }

    const std::string &Summary() const {
        if (!_sealed) {
            throw std::runtime_error("Classification admission is incomplete");
        }
        return _summary;
    }

    bool Sealed() const { return _sealed; }

    bool StockEquivalent() const { return _sealed && _stockEquivalent; }

private:
    struct Entry {
        std::uint8_t kind = 0;
        std::optional<Digest> pristine, value, strictPristine, strictValue;
        Report report, strictReport;
    };

    struct Mod {
        std::wstring directory;
        PublicationClaim claim;
        bool unboundDeclarations = false;
        Report report, strictReport;
    };

    static std::pair<std::string, std::string> Key(const std::string &family, const std::string &member) {
        return std::make_pair(LayerPath::Lower(family), LayerPath::Lower(LayerPath::Relative(member)));
    }

    static std::wstring NormalizePath(std::wstring path) {
        std::replace(path.begin(), path.end(), L'/', L'\\');
        std::transform(path.begin(), path.end(), path.begin(),
                       [](wchar_t c) { return static_cast<wchar_t>(towlower(c)); });
        return path;
    }

    static const char *Name(Outcome outcome) {
        switch (outcome) {
        case Outcome::Gameplay:
            return "gameplay";
        case Outcome::Presentation:
            return "presentation";
        case Outcome::Mixed:
            return "mixed";
        default:
            return "unknown";
        }
    }

    static std::string Quote(std::string_view value) {
        constexpr char HEX[] = "0123456789abcdef";
        std::string output = "\"";
        for (const unsigned char byte : value) {
            if (byte == '"' || byte == '\\') {
                output.push_back('\\');
                output.push_back(static_cast<char>(byte));
            } else if (byte < 32) {
                output += "\\u00";
                output.push_back(HEX[byte >> 4]);
                output.push_back(HEX[byte & 15]);
            } else {
                output.push_back(static_cast<char>(byte));
            }
        }
        output.push_back('"');
        return output;
    }

    static void EvidenceJson(std::ostream &json, const Report &report) {
        json << '[';
        bool first = true;
        for (const auto &entry : report.evidence) {
            if (!first) {
                json << ',';
            }
            first = false;
            json << "{\"class\":" << Quote(entry.objectClass) << ",\"propertyOwner\":" << Quote(entry.propertyOwner)
                 << ",\"property\":" << Quote(entry.propertyName) << ",\"objectIndex\":" << entry.objectIndex
                 << ",\"impact\":" << Quote(Name(entry.impact)) << ",\"reason\":" << Quote(entry.reason) << '}';
        }
        json << ']';
    }

    void Mutable() const {
        if (_sealed) {
            throw std::runtime_error("Admitted classification is immutable");
        }
    }

    bool _sealed = false;
    bool _stockEquivalent = false;
    bool _unresolved = false;
    std::uint32_t _dependencies = 0;
    std::optional<Digest> _anchor;
    std::map<std::pair<std::string, std::string>, Entry> _entries;
    std::map<std::string, Mod> _mods;
    std::map<std::string, std::string> _aliases;
    std::map<std::string, std::string> _nations;
    std::map<std::wstring, std::string> _inputs;
    std::vector<std::shared_ptr<const void>> _leases;
    std::set<std::string> _boundaryReasons;
    Report _report;
    std::string _mountIdentity;
    std::string _gameplayIdentity;
    std::string _json;
    std::string _summary;
};

}
