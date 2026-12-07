#pragma once

#include "../../memory/PreparationHeap.h"

namespace wrg::ndf {

inline std::string MountPreparation::ClassificationFamily(const std::wstring &target) {
    auto path = LayerPath::Relative(wrg::mods::MetadataFile::Utf8(target.c_str()));
    const auto lower = LayerPath::Lower(path);
    const std::string prefix = "data/wargame/pc/";
    if (lower.starts_with(prefix)) {
        const auto tail = path.substr(prefix.size());
        const auto leaf = tail.find_last_of('/');
        if (leaf != std::string::npos) {
            const auto revisions = tail.substr(0, leaf);
            if (!revisions.empty() && revisions.find_first_not_of("0123456789/") == std::string::npos) {
                return LayerPath::Family(tail.substr(leaf + 1));
            }
        }
    }
    return LayerPath::Family(path);
}

inline void MountPreparation::RegisterClassification(const wchar_t *modsRoot, const wchar_t (*mods)[128],
                                                     const std::vector<wrg::mods::Manifest> &manifests) {
    for (std::size_t index = 0; index < manifests.size(); ++index) {
        _classification->RegisterMod(mods[index], std::wstring(modsRoot) + L"\\" + mods[index],
                                     manifests[index].Classification());
    }
}

inline void MountPreparation::PrepareClassification(DocumentRepository &documents) {
    if (!_effective) {
        _stockOnly =
            std::make_unique<EffectiveBaseline>(_gameDirectory, L"", wrg::mods::Delivery::Replace, wrg_revision_base());
    }
    const auto &inventory = _effective ? *_effective : *_stockOnly;
    const auto stock = inventory.StockArchives("NDF_Win.dat");
    if (stock.empty()) {
        _classification->Unresolved("pristine-primary-archive-unavailable");
    } else {
        const auto &primary = __Archive(stock.back(), _game);
        _classification->Anchor(wrg_revision_base(), primary.digest);
        if (!_baseline) {
            _baseline = &primary;
        }
        if (_baseline->digest != primary.digest) {
            _classification->Unresolved("layer-pristine-reference-differs-from-native-stock");
        }
    }
    const auto state = _classification;
    const auto owner = _effective && !_locations.empty()
                           ? wrg::mods::MetadataFile::Utf8(_locations.front().name.c_str())
                           : std::string{};
    documents.Observe([state, owner](const std::string &family, const std::string &member,
                                     const classification::DocumentEvidence &evidence) {
        state->Document(family, member, evidence, owner);
    });
}

inline void MountPreparation::ClassifyFamily(const std::string &family) {
    using Classification = classification::ContentClassification;
    const auto &inventory = _effective ? *_effective : *_stockOnly;
    Assets pristine, effective;
    bool completeCoverage = true;
    const bool complete = family == "NDF_Win.dat" || family.find('/') != std::string::npos;
    for (const auto &path : inventory.StockArchives(family)) {
        if (complete) {
            pristine.clear();
        }
        const auto admitted = _inputs.find(path);
        if (admitted != _inputs.end()) {
            __Add(pristine, admitted->second.archive);
        } else {
            completeCoverage = false;
            _classification->Unresolved("stock-auxiliary-not-admitted: " + family);
        }
    }
    const auto foundFamily = _families.find(family);
    if (complete && foundFamily != _families.end() && foundFamily->second.effective) {
        __Add(effective, foundFamily->second.effective->archive);
    } else if (_effective) {
        for (const auto &path : _effective->Archives(family)) {
            if (complete) {
                effective.clear();
            }
            const auto admitted = _inputs.find(path);
            if (admitted != _inputs.end()) {
                __Add(effective, admitted->second.archive);
            } else {
                completeCoverage = false;
                _classification->Unresolved("effective-auxiliary-not-admitted: " + family);
            }
        }
    } else {
        effective = pristine;
    }
    const auto baseline = effective;
    for (const auto *input : __Native(family)) {
        __Add(effective, input->archive);
    }
    const auto digest = [](const Assets &assets, const std::string &key) -> std::optional<Classification::Digest> {
        const auto found = assets.find(key);
        return found == assets.end() ? std::nullopt
                                     : std::optional(found->second.archive->MemberDigest(*found->second.entry));
    };
    const auto baselineOwner = _effective && !_locations.empty()
                                   ? wrg::mods::MetadataFile::Utf8(_locations.front().name.c_str())
                                   : std::string{};
    std::map<std::pair<const ArchiveReader *, const ArchiveReader::Entry *>, classification::Report> nativeDocuments;
    std::map<std::pair<const ArchiveReader *, const ArchiveReader::Entry *>, const char *> nativeRules;
    const auto nativeRule = [&](const Assets &source, const std::string &key) -> const char * {
        const auto found = source.find(key);
        if (found == source.end()) {
            return nullptr;
        }
        const auto identity = std::make_pair(found->second.archive.get(), found->second.entry);
        if (const auto cached = nativeRules.find(identity); cached != nativeRules.end()) {
            return cached->second;
        }
        const char *rule = nullptr;
        try {
            const auto bytes = found->second.archive->Read(*found->second.entry);
            rule = classification::NativeResourceRules::Inspect(key, bytes);
        } catch (const std::exception &) {
        }
        nativeRules.emplace(identity, rule);
        return rule;
    };
    const auto nativeReport = [&](const Assets &before, const Assets &after, const std::string &key) {
        if (const auto current = after.find(key); current != after.end()) {
            const auto identity = std::make_pair(current->second.archive.get(), current->second.entry);
            if (const auto cached = nativeDocuments.find(identity); cached != nativeDocuments.end()) {
                return cached->second;
            }
            if (classification::TextureRules::Path(key)) {
                auto report = Classification::Unknown("archive.member-semantics-unresolved");
                try {
                    const memory::PreparationHeap::Persistent persistent;
                    (void)composition::PropertyValues{}.Read();
                    memory::PreparationHeap::Scope heap;
                    std::optional<std::vector<std::uint8_t>> original;
                    if (const auto old = before.find(key); old != before.end()) {
                        original = old->second.archive->Read(*old->second.entry);
                    }
                    composition::DocumentResolver::Inspect(
                        std::move(original), current->second.archive->Read(*current->second.entry), {},
                        [&report, &key](const composition::Document *reference, const composition::Document *selected,
                                        const composition::Document &final,
                                        const std::vector<composition::LayerDelta> &layers, bool exactTopology) {
                            const auto evidence =
                                Classification::AnalyzeDocument(reference, selected, final, layers, exactTopology, key);
                            const memory::PreparationHeap::Persistent persistent;
                            report = evidence.strictReport;
                        });
                    heap.Deactivate();
                } catch (const std::exception &) {
                }
                nativeDocuments.emplace(identity, report);
                return report;
            }
        }
        if (!classification::NativeResourceRules::Candidate(key)) {
            return Classification::Unknown(after.contains(key) ? "archive.member-semantics-unresolved"
                                                               : "archive.member-removed");
        }
        const auto *initial = nativeRule(before, key);
        const auto *final = nativeRule(after, key);
        if ((before.contains(key) && !initial) || (after.contains(key) && !final) || (!initial && !final)) {
            return Classification::Unknown("archive.member-semantics-unresolved");
        }
        return Classification::LocalPresentation(final ? final : initial);
    };
    if (!completeCoverage) {
        const auto unresolved = Classification::Unknown("archive.family-input-coverage-unresolved");
        for (const auto &location : _locations) {
            _classification->ModEvidence(wrg::mods::MetadataFile::Utf8(location.name.c_str()), unresolved);
        }
    }
    const auto resourceEvidence = _resourceEvidence.find(family);
    std::set<std::string> members;
    std::set<std::string> classifiedDocuments;
    for (const auto &entry : pristine) {
        members.insert(entry.first);
    }
    for (const auto &entry : effective) {
        members.insert(entry.first);
    }
    for (const auto &key : members) {
        if (resourceEvidence != _resourceEvidence.end() && resourceEvidence->second.contains(key)) {
            continue;
        }
        if (foundFamily != _families.end() && foundFamily->second.routes.contains(key)) {
            continue;
        }
        const auto before = digest(pristine, key), after = digest(effective, key);
        if (before == after) {
            continue;
        }
        const auto current = effective.find(key);
        if (current != effective.end() && current->second.archive->IsNdf(key, *current->second.entry)) {
            try {
                const memory::PreparationHeap::Persistent persistent;
                (void)composition::PropertyValues{}.Read();
                memory::PreparationHeap::Scope heap;
                std::optional<std::vector<std::uint8_t>> original;
                if (const auto old = pristine.find(key); old != pristine.end()) {
                    original = old->second.archive->Read(*old->second.entry);
                }
                const auto owner = baselineOwner;
                const auto state = _classification;
                const auto identity = std::make_pair(current->second.archive.get(), current->second.entry);
                composition::DocumentResolver::Inspect(
                    std::move(original), current->second.archive->Read(*current->second.entry), {},
                    [state, family, key, owner, identity,
                     &nativeDocuments](const composition::Document *reference, const composition::Document *selected,
                                       const composition::Document &final,
                                       const std::vector<composition::LayerDelta> &layers, bool exactTopology) {
                        const auto evidence =
                            Classification::AnalyzeDocument(reference, selected, final, layers, exactTopology, key);
                        const memory::PreparationHeap::Persistent persistent;
                        state->Document(family, key, evidence, owner);
                        if (classification::TextureRules::Path(key)) {
                            nativeDocuments.insert_or_assign(identity, evidence.strictReport);
                        }
                    });
                heap.Deactivate();
                classifiedDocuments.insert(key);
                continue;
            } catch (const std::exception &) {
            }
        }
        _classification->Member(family, key, before, after, nativeReport(pristine, effective, key));
    }
    if (resourceEvidence != _resourceEvidence.end()) {
        for (const auto &[key, evidence] : resourceEvidence->second) {
            _classification->Member(family, key, evidence.pristine, evidence.effective, evidence.report);
        }
    }
    if (!baselineOwner.empty()) {
        std::set<std::string> baselineMembers;
        for (const auto &entry : pristine) {
            baselineMembers.insert(entry.first);
        }
        for (const auto &entry : baseline) {
            baselineMembers.insert(entry.first);
        }
        for (const auto &key : baselineMembers) {
            if (digest(pristine, key) == digest(baseline, key)) {
                continue;
            }
            if (foundFamily != _families.end() && foundFamily->second.routes.contains(key)) {
                continue;
            }
            if (classifiedDocuments.contains(key) && digest(baseline, key) == digest(effective, key)) {
                continue;
            }
            _classification->ModEvidence(baselineOwner, nativeReport(pristine, baseline, key));
        }
    }
    for (const auto &location : _locations) {
        const auto native = location.native.find(family);
        if (native == location.native.end()) {
            continue;
        }
        Assets supplied;
        __Add(supplied, native->second->archive);
        for (const auto &[key, entry] : native->second->archive->Entries()) {
            if (digest(pristine, key) != std::optional(native->second->archive->MemberDigest(entry))) {
                _classification->ModEvidence(wrg::mods::MetadataFile::Utf8(location.name.c_str()),
                                             nativeReport(pristine, supplied, key));
            }
        }
    }
}

inline void MountPreparation::FinalizeClassification(MountResult &output, DocumentRepository &documents) {
    using Classification = classification::ContentClassification;
    std::set<std::string> families{"NDF_Win.dat"};
    for (const auto &[family, source] : _families) {
        families.insert(family);
    }
    for (const auto &location : _locations) {
        for (const auto &[family, input] : location.native) {
            families.insert(family);
        }
    }
    for (const auto &target : _targets) {
        const auto targetKey =
            LayerPath::Lower(LayerPath::Relative(wrg::mods::MetadataFile::Utf8(target.name.c_str())));
        if (_resourceKeys.contains(targetKey)) {
            continue;
        }
        if (_inputs.contains(target.path)) {
            families.insert(ClassificationFamily(target.name));
        } else {
            const auto auxiliary = _auxiliary.find(target.path);
            if (auxiliary != _auxiliary.end()) {
                _classification->Member(
                    "@archive", LayerPath::Relative(wrg::mods::MetadataFile::Utf8(target.name.c_str())), std::nullopt,
                    auxiliary->second.digest, Classification::Unknown("archive.opaque-baseline-resource"),
                    _locations.empty() ? std::string{}
                                       : wrg::mods::MetadataFile::Utf8(_locations.front().name.c_str()));
            }
        }
    }
    for (const auto &target : _baselinePacks) {
        if (_inputs.contains(target.path)) {
            families.insert(ClassificationFamily(target.name));
        } else {
            const auto auxiliary = _auxiliary.find(target.path);
            if (auxiliary != _auxiliary.end()) {
                _classification->Member(
                    "@archive", LayerPath::Relative(wrg::mods::MetadataFile::Utf8(target.name.c_str())), std::nullopt,
                    auxiliary->second.digest, Classification::Unknown("archive.opaque-baseline-resource"),
                    _locations.empty() ? std::string{}
                                       : wrg::mods::MetadataFile::Utf8(_locations.front().name.c_str()));
            }
        }
    }
    for (const auto &family : families) {
        ClassifyFamily(family);
    }
    if (_tow.Present()) {
        _classification->Member("@runtime", "towselect.rules.bin", std::nullopt,
                                Sha256::Digest(_tow.Encode("NDF_Win.dat", {})),
                                Classification::Gameplay("native.weapon-selection"));
    }
    if (_interface.Present()) {
        const auto bytes = _interface.Encode();
        _classification->Member("@runtime", "interface.rules.bin", std::nullopt, Sha256::Digest(bytes),
                                Classification::ClassifyInterface(bytes));
    }
    for (const auto &[path, input] : _inputs) {
        _classification->Input(path, input.digest);
        _classification->Retain(input.archive);
    }
    for (const auto &[path, input] : _auxiliary) {
        _classification->Input(path, input.digest);
        _classification->Retain(input.file);
    }
    output.SetClassification(_classification);
    documents.Observe({});
}

inline MountResult MountPreparation::InspectStandalone(const wchar_t *gameDirectory, const wchar_t *modsRoot,
                                                       const wchar_t (*mods)[128],
                                                       const std::vector<wrg::mods::Manifest> &manifests) {
    MountPreparation preparation(gameDirectory);
    preparation.RegisterClassification(modsRoot, mods, manifests);
    MountResult output;
    DocumentRepository documents;
    try {
        if (manifests.size() > 1) {
            throw std::runtime_error("Standalone classification requires one effective baseline");
        }
        if (!manifests.empty()) {
            const std::wstring name = mods[0];
            const auto directory = std::wstring(modsRoot) + L"\\" + name;
            const LockedPath root(directory, true);
            preparation.CaptureBaseline(name, directory, root, manifests.front().Mode(), wrg_revision_base());
        }
        preparation.PrepareClassification(documents);
        preparation.FinalizeClassification(output, documents);
    } catch (const std::exception &error) {
        preparation._classification->Unresolved(std::string("standalone-admission: ") + error.what());
        for (std::size_t index = 0; index < manifests.size(); ++index) {
            preparation._classification->ModEvidence(
                wrg::mods::MetadataFile::Utf8(mods[index]),
                classification::ContentClassification::Unknown("standalone.admission-unresolved"));
        }
        for (const auto &[path, input] : preparation._inputs) {
            preparation._classification->Input(path, input.digest);
            preparation._classification->Retain(input.archive);
        }
        output.SetClassification(preparation._classification);
    }
    return output;
}

}
