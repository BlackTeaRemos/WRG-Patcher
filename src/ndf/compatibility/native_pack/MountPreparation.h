#pragma once

#include "ArchiveFile.h"
#include "ArchiveView.h"
#include "../../../extensions/trust/Sha256.h"
#include "EffectiveBaseline.h"
#include <filesystem>
#include <utility>
#include "LayerManifest.h"
#include "MountResult.h"
#include "../../../mods/delivery/Manifest.h"
#include "../../../mods/delivery/BaselineAdmission.h"
#include "../../../mods/delivery/ResourceDelta.h"
#include "../../composition/DocumentResolver.h"
#include "../../resolution/DocumentRepository.h"
#include "../../runtime/InterfaceRules.h"
#include "../../runtime/TowRules.h"

namespace wrg::ndf {

class MountPreparation final {
public:
    static MountResult InspectStandalone(const wchar_t *gameDirectory, const wchar_t *modsRoot,
                                         const wchar_t (*mods)[128], const std::vector<wrg::mods::Manifest> &manifests);

    static MountResult Prepare(const wchar_t *gameDirectory, const wchar_t *modsRoot, const wchar_t (*mods)[128],
                               const std::vector<wrg::mods::Manifest> &manifests, DocumentRepository &documents,
                               unsigned int baseRevision, int baselineIndex, const std::vector<int> &layers) {
        const LockedPath root(modsRoot, true);
        MountPreparation preparation(gameDirectory);
        preparation.RegisterClassification(modsRoot, mods, manifests);
        if (std::any_of(manifests.begin(), manifests.end(),
                        [](const auto &manifest) { return manifest.Dependent(); })) {
            preparation._admission = std::make_unique<wrg::mods::BaselineAdmission>(
                modsRoot, mods, manifests, baseRevision, baselineIndex, layers);
            auto retain = [&](int index) {
                const auto &captured = preparation._admission->At(index).artifact;
                for (const auto &input : captured.inputs) {
                    preparation._classification->Retain(input);
                }
            };
            if (baselineIndex >= 0) {
                retain(baselineIndex);
                preparation._baselineOwner = preparation._admission->At(baselineIndex).artifact.modId;
            }
            for (const auto index : layers) {
                retain(index);
            }
        }
        if (baselineIndex >= 0) {
            const std::wstring name = mods[baselineIndex];
            const auto directory = LayerPath::Child(modsRoot, wrg::mods::MetadataFile::Utf8(name.c_str()));
            const LockedPath mod(directory, true);
            mod.RequireInside(root);
            preparation.CaptureBaseline(name, directory, mod, manifests.at(baselineIndex).Mode(), baseRevision);
        }
        const auto baselineTiers = preparation._effective && !preparation._effective->TierDirectory().empty() ? 1u : 0u;
        if (layers.empty() || layers.size() + baselineTiers > WRG_MAX_TIERS) {
            throw std::runtime_error("Invalid effective baseline and layered tier count");
        }
        for (const int index : layers) {
            const std::wstring name = mods[index];
            const std::wstring modDirectory = LayerPath::Child(modsRoot, wrg::mods::MetadataFile::Utf8(name.c_str()));
            const LockedPath mod(modDirectory, true);
            mod.RequireInside(root);
            const auto &tier = manifests[index].TierDirectory();
            preparation.__Capture(name, modDirectory, mod, tier,
                                  preparation._admission ? &preparation._admission->At(index) : nullptr);
        }
        return preparation.__Build(modsRoot, documents, baseRevision);
    }

private:
    using Digest = composition::LayerDelta::Digest;
    using Assets = std::map<std::string, ArchiveView::Asset>;

    struct PathLess {
        bool operator()(const std::wstring &left, const std::wstring &right) const {
            return _wcsicmp(left.c_str(), right.c_str()) < 0;
        }
    };

    struct Input {
        std::shared_ptr<const ArchiveReader> archive;
        Digest digest;
        std::wstring path;
    };

    struct Route {
        std::string member;
        const Input *carrier = nullptr;
        std::vector<DocumentRepository::LayerSource> layers;
        const Input *effective = nullptr;
    };

    struct Family {
        const Input *carrier = nullptr;
        std::map<std::string, Route> routes;
        const Input *effective = nullptr;
    };

    struct Target {
        std::wstring name;
        std::wstring path;
        std::shared_ptr<const void> lease;
    };

    struct Auxiliary {
        std::shared_ptr<const ArchiveFile> file;
        Digest digest;
    };

    struct ResourceInput {
        std::string member;
        std::shared_ptr<const ArchiveFile> file;
        Digest stage;
    };

    struct ResourceEvidence {
        std::optional<Digest> pristine;
        Digest effective;
        classification::Report report;
    };

    struct Location {
        std::wstring name;
        std::wstring directory;
        std::wstring tier;
        std::string ruleTarget;
        std::map<std::string, const Input *> native;
        std::map<std::string, std::map<std::string, ResourceInput>> resources;
    };

    explicit MountPreparation(std::wstring directory)
        : _gameDirectory(std::move(directory)), _game(_gameDirectory, true) {
        __Fingerprint("wrg-native-ndf-view-3");
    }

    void __Fingerprint(std::span<const std::uint8_t> bytes) {
        const auto size = composition::ByteWriter::Size(bytes.size());
        const std::array<std::uint8_t, 4> length{static_cast<std::uint8_t>(size), static_cast<std::uint8_t>(size >> 8),
                                                 static_cast<std::uint8_t>(size >> 16),
                                                 static_cast<std::uint8_t>(size >> 24)};
        _fingerprint.Update(length);
        if (!bytes.empty()) {
            _fingerprint.Update(bytes);
        }
    }

    void __Fingerprint(std::string_view text) {
        __Fingerprint(std::span(reinterpret_cast<const std::uint8_t *>(text.data()), text.size()));
    }

    const Input &__Archive(const std::wstring &path, const LockedPath &root) {
        if (auto found = _inputs.find(path); found != _inputs.end()) {
            return found->second;
        }
        auto archive = std::make_shared<ArchiveReader>(path, root);
        auto digest = archive->Digest();
        return _inputs.emplace(path, Input{std::move(archive), digest, path}).first->second;
    }

    const Input *__Stock(const std::string &path, const std::string &family) {
        const bool standalone = family.find('/') != std::string::npos;
        if (path.empty() && standalone) {
            return nullptr;
        }
        auto key = LayerPath::Lower(path);
        auto expected = LayerPath::Lower(family);
        if (standalone ? key != expected : (!key.starts_with("data/wargame/pc/") || !key.ends_with("/" + expected))) {
            throw std::runtime_error("Pristine carrier is outside the declared game content path: " + path);
        }
        const auto content = LayerPath::Child(
            _gameDirectory, standalone && expected.starts_with("maps/") ? "Maps/WarGame/PC" : "Data/WarGame/PC");
        const LockedPath stock(content, true);
        stock.RequireInside(_game);
        return &__Archive(LayerPath::Child(_gameDirectory, path), stock);
    }

    std::vector<std::uint8_t> __Read(const std::wstring &path, const LockedPath &root, std::uint32_t maximum) {
        const auto source = std::make_shared<ArchiveFile>(path);
        source->RequireInside(root);
        _classification->Retain(source);
        if (source->Length() > maximum) {
            throw std::runtime_error("Layered document or rules exceed the input limit");
        }
        auto bytes = source->Read(0, source->Length());
        const auto digest = Sha256::Digest(bytes);
        __Fingerprint(digest);
        _classification->Input(path, digest);
        return bytes;
    }

    static bool PrimaryTarget(const std::wstring &path) {
        const std::wstring prefix = L"Data\\WarGame\\PC\\";
        if (path.size() <= prefix.size() || _wcsnicmp(path.c_str(), prefix.c_str(), prefix.size()) != 0) {
            return false;
        }
        const auto tail = path.substr(prefix.size());
        const auto slash = tail.find(L'\\');
        return slash != std::wstring::npos && slash != 0 &&
               tail.substr(0, slash).find_first_not_of(L"0123456789") == std::wstring::npos &&
               _wcsicmp(tail.c_str() + slash + 1, L"NDF_Win.dat") == 0;
    }

    std::wstring RelativeGamePath(const std::wstring &path) const {
        const auto relative = std::filesystem::path(path).lexically_relative(_gameDirectory).wstring();
        LayerPath::Relative(wrg::mods::MetadataFile::Utf8(relative.c_str()));
        return relative;
    }

    std::pair<std::shared_ptr<const void>, Digest> Pin(const std::wstring &path) {
        if (auto found = _inputs.find(path); found != _inputs.end()) {
            return {found->second.archive, found->second.digest};
        }
        if (auto found = _auxiliary.find(path); found != _auxiliary.end()) {
            return {found->second.file, found->second.digest};
        }
        auto file = std::make_shared<ArchiveFile>(path);
        file->RequireInside(_game);
        if (_wcsicmp(std::filesystem::path(path).extension().c_str(), L".dat") == 0 && file->Length() >= 4) {
            const auto prefix = file->Read(0, 4);
            if (std::equal(prefix.begin(), prefix.end(), "edat")) {
                const auto &input = __Archive(path, _game);
                return {input.archive, input.digest};
            }
        }
        const auto digest = file->Digest();
        auto found = _auxiliary.emplace(path, Auxiliary{std::move(file), digest}).first;
        return {found->second.file, found->second.digest};
    }

    void CaptureBaseline(const std::wstring &name, const std::wstring &directory, const LockedPath &root,
                         wrg::mods::Delivery mode, unsigned int baseRevision) {
        _effective = std::make_unique<EffectiveBaseline>(_gameDirectory, directory, mode, baseRevision);
        __Fingerprint("effective-baseline");
        __Fingerprint(wrg::mods::MetadataFile::Utf8(name.c_str()));
        __Fingerprint(mode == wrg::mods::Delivery::Append ? "append" : "replace");
        __Fingerprint(std::to_string(_effective->Revision()));
        const auto metadata =
            LockedPath::Exists(directory + L"\\mod.json") ? directory + L"\\mod.json" : directory + L"\\wrd_mod.json";
        if (LockedPath::Exists(metadata)) {
            __Read(metadata, root, 1024u * 1024u);
        }
        for (const auto &route : _effective->Routes()) {
            const auto [lease, digest] = Pin(route.path);
            __Fingerprint(wrg::mods::MetadataFile::Utf8(route.target.c_str()));
            __Fingerprint(wrg::mods::MetadataFile::Utf8(RelativeGamePath(route.path).c_str()));
            __Fingerprint(digest);
            _targets.push_back({route.target, route.path, lease});
        }
        for (const auto &pack : _effective->TierPacks()) {
            const auto [lease, digest] = Pin(pack.path);
            __Fingerprint("baseline-tier");
            __Fingerprint(wrg::mods::MetadataFile::Utf8(pack.target.c_str()));
            __Fingerprint(digest);
            _baselinePacks.push_back({pack.target, pack.path, lease});
        }
        const auto primary = _effective->Archives("NDF_Win.dat");
        const auto prefix = directory + L"\\";
        std::string ruleTarget = "NDF_Win.dat";
        if (!primary.empty() && primary.back().size() > prefix.size() &&
            _wcsnicmp(primary.back().c_str(), prefix.c_str(), prefix.size()) == 0) {
            ruleTarget =
                LayerPath::Relative(wrg::mods::MetadataFile::Utf8(primary.back().substr(prefix.size()).c_str()));
        }
        __Fingerprint(ruleTarget);
        Location location{name, directory, _effective->TierDirectory(), ruleTarget, {}};
        CaptureRules(location, root);
        _locations.push_back(std::move(location));
    }

    void CaptureRules(const Location &location, const LockedPath &root) {
        const auto rules = LayerPath::Child(location.directory, "towselect.rules.bin");
        if (LockedPath::Exists(rules)) {
            __Fingerprint("towselect.rules.bin");
            _tow.Merge(__Read(rules, root, 64 * 1024), location.ruleTarget);
            _classification->ModEvidence(wrg::mods::MetadataFile::Utf8(location.name.c_str()),
                                         classification::ContentClassification::Gameplay("native.weapon-selection"));
        }
        const auto interfaceRules = LayerPath::Child(location.directory, "interface.rules.bin");
        if (LockedPath::Exists(interfaceRules)) {
            __Fingerprint("interface.rules.bin");
            const auto bytes = __Read(interfaceRules, root, 52 + 256 * 80);
            _interface.Merge(bytes);
            _classification->ModEvidence(wrg::mods::MetadataFile::Utf8(location.name.c_str()),
                                         classification::ContentClassification::ClassifyInterface(bytes));
        }
    }

    const Input *EffectiveDocument(const std::string &family, const std::string &key, const Input *pristine) {
        if (!_effective) {
            return pristine;
        }
        const auto paths = _effective->Archives(family);
        const bool complete = family == "NDF_Win.dat" || family.find('/') != std::string::npos;
        for (auto path = paths.rbegin(); path != paths.rend(); ++path) {
            const auto &input = __Archive(*path, _game);
            if (complete || input.archive->Entries().contains(key)) {
                __Fingerprint("effective-document");
                __Fingerprint(family);
                __Fingerprint(key);
                __Fingerprint(input.digest);
                return &input;
            }
        }
        __Fingerprint("absent-effective-document");
        __Fingerprint(family);
        __Fingerprint(key);
        return nullptr;
    }

    void __Capture(const std::wstring &name, const std::wstring &directory, const LockedPath &root,
                   const std::wstring &tier, const wrg::mods::BaselineAdmission::Entry *admission = nullptr) {
        const auto manifestPath = LayerPath::Child(directory, "mod.json");
        const LockedPath metadata(manifestPath, false);
        metadata.RequireInside(root);
        _classification->Retain(std::make_shared<ArchiveFile>(manifestPath));
        const auto manifest = LayerManifest::Read(manifestPath);
        if (manifest.format == 2 &&
            (!admission || !admission->artifact.baseline ||
             admission->artifact.baseline->Identity() != manifest.declaredBaseline->Identity())) {
            throw std::runtime_error("Dependent NDF manifest has not passed complete parent admission");
        }
        if (manifest.declaredBaseline) {
            __Fingerprint("dependent-baseline-v1");
            __Fingerprint(manifest.declaredBaseline->Identity());
        }
        _classification->RegisterAlias(manifest.modId, name);
        if (!_owners.insert(manifest.modId).second) {
            throw std::runtime_error("Duplicate stable NDF mod identity: " + manifest.modId);
        }
        const auto tierName = std::filesystem::path(tier).filename().wstring();
        const auto tierUtf8 = wrg::mods::MetadataFile::Utf8(tierName.c_str());
        const auto ruleTarget = tierUtf8 + "/NDF_Win.dat";
        __Fingerprint(wrg::mods::MetadataFile::Utf8(name.c_str()));
        __Fingerprint(manifest.modId);
        __Fingerprint(ruleTarget);
        if (tierName.empty() || tierName.size() > 10 || tierName.find_first_not_of(L'0') == std::wstring::npos ||
            (tierName.size() == 10 && tierName > L"4294967295")) {
            throw std::runtime_error("Layered mod tier must be a positive native revision");
        }
        const auto *baseline = __Stock(manifest.baseline, "NDF_Win.dat");
        if (_baseline && _baseline->digest != baseline->digest) {
            throw std::runtime_error("Enabled mods declare different complete NDF baselines");
        }
        _baseline = baseline;
        __Fingerprint(baseline->digest);
        Location location{name, directory, tier, ruleTarget, {}};
        for (const auto &pack : manifest.packs) {
            const auto family = LayerPath::InventoryFamily(pack, tierUtf8);
            const auto &archive = __Archive(LayerPath::Child(directory, pack), root);
            archive.archive->RequireAssetOnly();
            if (!location.native.emplace(family, &archive).second) {
                throw std::runtime_error("Duplicate layered native archive family: " + family);
            }
            __Fingerprint("native-pack");
            __Fingerprint(family);
            __Fingerprint(archive.digest);
            if (family.find('/') != std::string::npos) {
                _families.try_emplace(family);
            }
        }
        std::set<std::pair<std::string, std::string>> seen;
        for (const auto &document : manifest.documents) {
            const auto key = LayerPath::Lower(document.member);
            if (!seen.emplace(document.family, key).second) {
                throw std::runtime_error("Duplicate NDF document in layered mod: " + document.member);
            }
            const auto *carrier = __Stock(document.carrier, document.family);
            if (document.family == "NDF_Win.dat" && carrier->digest != baseline->digest) {
                throw std::runtime_error("NDF document carrier differs from the complete pristine baseline");
            }
            __Fingerprint(document.family);
            __Fingerprint(document.member);
            if (carrier) {
                __Fingerprint(carrier->digest);
            } else {
                __Fingerprint("absent-pristine-container");
            }
            auto delta = std::make_shared<ArchiveFile>(LayerPath::Child(directory, document.delta));
            delta->RequireInside(root);
            if (!delta->Length() || delta->Length() > DocumentRepository::MAXIMUM_LAYER_BYTES) {
                throw std::runtime_error("Layered document exceeds the input limit");
            }
            const auto deltaDigest = delta->Digest();
            __Fingerprint(deltaDigest);
            _classification->Input(LayerPath::Child(directory, document.delta), deltaDigest);
            auto &family = _families[document.family];
            if (document.family.find('/') != std::string::npos && !family.routes.empty() && carrier != family.carrier) {
                throw std::runtime_error("Standalone NDF archive declares inconsistent carriers");
            }
            family.carrier = carrier;
            auto [found, added] = family.routes.try_emplace(key, Route{document.member, carrier, {}});
            if (!added && (bool(carrier) != bool(found->second.carrier) ||
                           (carrier && found->second.carrier->digest != carrier->digest))) {
                throw std::runtime_error("Layered NDF member declares inconsistent carriers");
            }
            if (const auto resources = _resourceKeys.find(document.family);
                resources != _resourceKeys.end() && resources->second.contains(key)) {
                throw std::runtime_error("Semantic NDF route collides with a resource delta");
            }
            DocumentRepository::LayerSource source{std::move(delta), manifest.modId, deltaDigest};
            source.format = manifest.format;
            if (manifest.declaredBaseline) {
                source.stackIdentity = manifest.declaredBaseline->Identity();
                auto canonicalMember = key;
                std::replace(canonicalMember.begin(), canonicalMember.end(), '\\', '/');
                if (const auto *expected =
                        manifest.declaredBaseline->Find(LayerPath::Lower(document.family), canonicalMember)) {
                    source.documentDigest = expected->digest;
                    source.identityDigest = expected->identityDigest;
                }
            }
            found->second.layers.push_back(std::move(source));
        }
        CaptureResources(manifest, location, root);
        CaptureRules(location, root);
        _locations.push_back(std::move(location));
    }

    static void __Add(Assets &assets, const std::shared_ptr<const ArchiveReader> &archive) {
        for (const auto &[key, entry] : archive->Entries()) {
            auto found = assets.find(key);
            auto name = found == assets.end() ? entry.name : found->second.name;
            assets.insert_or_assign(key, ArchiveView::Asset{std::move(name), archive, &entry, {}});
        }
    }

    std::vector<const Input *> __Native(const std::string &family) const {
        std::vector<const Input *> result;
        for (const auto &location : _locations) {
            if (auto found = location.native.find(family); found != location.native.end()) {
                result.push_back(found->second);
            }
        }
        return result;
    }

    static void __Resolve(const std::string &family, Family &source, Assets &assets, DocumentRepository &documents,
                          const std::string &baselineOwner) {
        for (auto &[key, route] : source.routes) {
            documents.Add(family, key, route.carrier ? route.carrier->archive : nullptr,
                          route.effective ? route.effective->archive : nullptr, std::move(route.layers), baselineOwner);
            auto existing = assets.find(key);
            auto name = existing == assets.end() ? route.member : existing->second.name;
            assets.insert_or_assign(
                key,
                ArchiveView::Asset{
                    std::move(name), nullptr, nullptr,
                    [&documents, family, key, member = route.member]() {
                        try {
                            return documents.TakeEncoded(family, key);
                        } catch (const std::exception &error) {
                            throw std::runtime_error(family + "/" + member + ": " + error.what());
                        }
                    },
                    [&documents, family, key](const std::shared_ptr<const VirtualDocumentStorage::Document> &admitted) {
                        documents.Publish(family, key,
                                          std::shared_ptr<const DocumentRepository::Bytes>(admitted, &admitted->bytes));
                    }});
        }
    }

    std::vector<std::wstring> __LinkedRoster(unsigned int baseRevision) const {
        if (!baseRevision) {
            throw std::runtime_error("Cannot establish stock revision for layered mounting");
        }
        namespace fs = std::filesystem;
        const fs::path rootPath(LayerPath::Child(_gameDirectory, "Data/WarGame/PC"));
        const LockedPath root(rootPath.wstring(), true);
        root.RequireInside(_game);
        const auto revision = std::to_wstring(baseRevision);
        fs::path terminal;
        for (const auto &parent : fs::directory_iterator(rootPath)) {
            const auto name = parent.path().filename().wstring();
            if (name.empty() || name.find_first_not_of(L"0123456789") != std::wstring::npos || !parent.is_directory()) {
                continue;
            }
            const auto candidate = parent.path() / revision;
            if (!LockedPath::Exists(candidate.wstring())) {
                continue;
            }
            const LockedPath predecessor(parent.path().wstring(), true);
            predecessor.RequireInside(root);
            const LockedPath linked(candidate.wstring(), true);
            linked.RequireInside(predecessor);
            if (!terminal.empty()) {
                throw std::runtime_error("Ambiguous linked stock revision predecessor");
            }
            terminal = candidate;
        }
        if (terminal.empty()) {
            terminal = rootPath / revision;
        }
        const LockedPath tip(terminal.wstring(), true);
        tip.RequireInside(root);
        std::vector<std::wstring> roster;
        for (const auto &entry : fs::directory_iterator(terminal)) {
            const auto name = entry.path().filename().wstring();
            if (_wcsicmp(entry.path().extension().c_str(), L".dat") != 0 ||
                _wcsicmp(name.c_str(), L"NDF_Win.dat") == 0) {
                continue;
            }
            const DWORD attrs = GetFileAttributesW(entry.path().c_str());
            if (attrs == INVALID_FILE_ATTRIBUTES ||
                (attrs & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT))) {
                throw std::runtime_error("Invalid stock linked archive roster entry");
            }
            roster.push_back(name);
        }
        if (roster.empty()) {
            throw std::runtime_error("Stock revision has no linked archive roster");
        }
        return roster;
    }

    MountResult __Build(const std::wstring &modsRoot, DocumentRepository &documents, unsigned int baseRevision) {
        const PreparationMetrics::Scope stage(L"mount-preparation");
        documents.Cache(LayerPath::Child(modsRoot, ".ndf-cache"));
        PrepareClassification(documents);
        _families["NDF_Win.dat"].carrier = _baseline;
        bool stockRoutingAvailable = !_effective;
        const auto &stockInventory = _effective ? *_effective : *_stockOnly;
        std::set<std::string> stockFamilies;
        for (const auto &[family, source] : _families) {
            stockFamilies.insert(family);
        }
        for (const auto &location : _locations) {
            for (const auto &[family, input] : location.native) {
                stockFamilies.insert(family);
            }
        }
        for (const auto &family : stockFamilies) {
            for (const auto &path : stockInventory.StockArchives(family)) {
                try {
                    const auto &input = __Archive(path, _game);
                    __Fingerprint("classification-stock-input");
                    __Fingerprint(family);
                    __Fingerprint(input.digest);
                } catch (const std::exception &) {
                    _classification->Unresolved("stock-family-input-unavailable: " + family);
                    stockRoutingAvailable = false;
                }
            }
        }
        std::map<std::string, std::vector<const Input *>> native;
        for (auto &[family, source] : _families) {
            const bool standalone = family.find('/') != std::string::npos;
            if (standalone && source.routes.empty() && LockedPath::Exists(LayerPath::Child(_gameDirectory, family))) {
                source.carrier = __Stock(family, family);
                __Fingerprint("standalone-stock");
                __Fingerprint(family);
                __Fingerprint(source.carrier->digest);
            }
            source.effective = source.carrier;
            if (_effective && (family == "NDF_Win.dat" || standalone)) {
                const auto paths = _effective->Archives(family);
                source.effective = paths.empty() ? nullptr : &__Archive(paths.back(), _game);
                __Fingerprint("effective-archive");
                __Fingerprint(family);
                if (source.effective) {
                    __Fingerprint(source.effective->digest);
                } else {
                    __Fingerprint("absent");
                }
            }
            for (auto &[key, route] : source.routes) {
                route.effective = EffectiveDocument(family, key, route.carrier);
            }
            native.emplace(family, __Native(family));
        }
        PrepareResourceInputs();
        const auto fingerprint = LayerPath::Lower(Sha256::Hex(_fingerprint.Finish()));
        _classification->MountIdentity(fingerprint);
        const auto directory = LayerPath::Child(modsRoot, ".virtual-ndf/" + fingerprint);
        MountResult output;
        output.SetBaseline(_effective ? _effective->TierDirectory() : std::wstring{},
                           _effective ? _effective->Revision() : baseRevision);
        if (_effective) {
            for (const auto &pack : _baselinePacks) {
                output.AddTierPack(_locations.front().name, pack.name, pack.path, pack.lease);
            }
        }
        for (const auto &location : _locations) {
            for (const auto &[family, input] : location.native) {
                if (family.find('/') == std::string::npos) {
                    output.AddTierPack(location.name, wrg::mods::MetadataFile::Wide(family), input->path,
                                       input->archive);
                }
            }
        }
        VirtualDocumentStorage storage;
        std::shared_ptr<const ArchiveView> primary;
        for (auto &[family, source] : _families) {
            Assets assets;
            const bool main = family == "NDF_Win.dat";
            const bool standalone = family.find('/') != std::string::npos;
            if ((main || standalone) && source.effective) {
                __Add(assets, source.effective->archive);
            } else if (standalone && !_effective && LockedPath::Exists(LayerPath::Child(_gameDirectory, family))) {
                throw std::runtime_error("New standalone NDF archive already exists in game data");
            }
            for (auto overlay : native.at(family)) {
                __Add(assets, overlay->archive);
            }
            ComposeResources(family, assets, storage);
            __Resolve(family, source, assets, documents, _baselineOwner);
            documents.Prepare(family);
            for (const auto &[key, route] : source.routes) {
                assets.at(key).checksum = documents.Checksum(family, key);
            }
            const auto *carrier = main || standalone          ? source.effective
                                  : native.at(family).empty() ? source.carrier
                                                              : native.at(family).back();
            if (!carrier && !native.at(family).empty()) {
                carrier = native.at(family).back();
            }
            const auto sector = carrier ? carrier->archive->Sector() : 8192;
            if (stockRoutingAvailable && !main && !standalone) {
                for (auto &[key, asset] : assets) {
                    if (!asset.document) {
                        continue;
                    }
                    asset.resource = storage.Admit(asset.document, asset.checksum);
                    if (asset.publish) {
                        asset.publish(asset.resource);
                    }
                    asset.document = {};
                    asset.publish = {};
                }
            }
            auto view = ArchiveView::Build(sector, assets, storage);
            auto path = LayerPath::Child(directory, family);
            output.AddPack(wrg::mods::MetadataFile::Wide(LayerPath::Member(family)), path, view);
            if (stockRoutingAvailable) {
                try {
                    const auto target = stockInventory.StockTarget(family);
                    auto stockView = view;
                    auto stockPath = path;
                    if (!main && !standalone) {
                        Assets replacement;
                        const auto terminal =
                            LayerPath::Child(_gameDirectory, wrg::mods::MetadataFile::Utf8(target.c_str()));
                        if (const auto admitted = _inputs.find(terminal); admitted != _inputs.end()) {
                            __Add(replacement, admitted->second.archive);
                        } else if (LockedPath::Exists(terminal)) {
                            throw std::runtime_error("Stock terminal archive was not admitted");
                        }
                        for (const auto &[key, asset] : assets) {
                            replacement.insert_or_assign(key, asset);
                        }
                        stockView = ArchiveView::Build(sector, replacement, storage);
                        stockPath = LayerPath::Child(directory, "__stock__/" + family);
                    }
                    output.AddStockPack(target, std::move(stockPath), std::move(stockView));
                } catch (const std::exception &) {
                    stockRoutingAvailable = false;
                }
            }
            if (main) {
                primary = std::move(view);
            }
        }
        for (const auto &family : stockFamilies) {
            if (!stockRoutingAvailable || _families.contains(family)) {
                continue;
            }
            try {
                const auto target = stockInventory.StockTarget(family);
                const auto terminal = LayerPath::Child(_gameDirectory, wrg::mods::MetadataFile::Utf8(target.c_str()));
                Assets replacement;
                if (const auto admitted = _inputs.find(terminal); admitted != _inputs.end()) {
                    __Add(replacement, admitted->second.archive);
                } else if (LockedPath::Exists(terminal)) {
                    throw std::runtime_error("Stock terminal archive was not admitted");
                }
                const auto overlays = __Native(family);
                for (const auto *overlay : overlays) {
                    __Add(replacement, overlay->archive);
                }
                const auto sector = overlays.empty() ? 8192 : overlays.back()->archive->Sector();
                auto view = ArchiveView::Build(sector, replacement, storage);
                output.AddStockPack(target, LayerPath::Child(directory, "__stock__/" + family), std::move(view));
            } catch (const std::exception &) {
                stockRoutingAvailable = false;
            }
        }
        BuildOpaqueResources(directory, output);
        for (const auto &target : _targets) {
            auto path = target.path;
            if (PrimaryTarget(target.name)) {
                path = LayerPath::Child(directory, "NDF_Win.dat");
            }
            output.AddTarget(target.name, std::move(path), target.lease);
        }
        for (const auto &location : _locations) {
            output.AddTarget(RelativeGamePath(LayerPath::Child(location.directory, location.ruleTarget)),
                             LayerPath::Child(directory, "NDF_Win.dat"), primary);
        }
        const auto hollowPath = LayerPath::Child(directory, "__hollow__/empty.dat");
        output.CompleteLinkedRoster(_effective ? _effective->LinkedRoster() : __LinkedRoster(baseRevision), hollowPath,
                                    ArchiveView::Build(8192, {}, storage));
        if (_tow.Present() || _interface.Present()) {
            __Rules(directory, *primary, output);
        }
        FinalizeClassification(output, documents);
        output.CompleteStockRoutes(stockRoutingAvailable);
        wrg_log(L"NDF-VIRTUAL-MOUNT", wrg::mods::MetadataFile::Wide(fingerprint).c_str(), directory.c_str());
        return output;
    }

    void __Rules(const std::wstring &directory, const ArchiveView &ndf, MountResult &output) {
        const auto digest = _tow.Present() ? ndf.Digest() : Digest{};
        const auto interfaceBytes = _interface.Present() ? _interface.Encode() : std::vector<std::uint8_t>{};
        for (const auto &mod : _locations) {
            const auto prefix = "runtime/" + wrg::mods::MetadataFile::Utf8(mod.name.c_str()) + "/";
            if (_tow.Present()) {
                auto file = std::make_shared<MemoryVirtualFile>(_tow.Encode(mod.ruleTarget, digest));
                const auto path = LayerPath::Child(directory, prefix + "towselect.rules.bin");
                output.AddRuntime(mod.name, L"towselect.rules.bin", path, file);
            }
            if (_interface.Present()) {
                const auto path = LayerPath::Child(directory, prefix + "interface.rules.bin");
                output.AddRuntime(mod.name, L"interface.rules.bin", path,
                                  std::make_shared<MemoryVirtualFile>(interfaceBytes));
            }
        }
    }

    void CaptureResources(const LayerManifest &manifest, Location &location, const LockedPath &root);
    void PrepareResourceInputs();
    std::optional<std::vector<std::uint8_t>> ResourceBase(const std::string &family, const std::string &key,
                                                          bool pristine);
    std::vector<std::uint8_t> ResolveResource(const std::string &family, const std::string &key);
    void ComposeResources(const std::string &family, Assets &assets, VirtualDocumentStorage &storage);
    void BuildOpaqueResources(const std::wstring &directory, MountResult &output);

    static std::string ClassificationFamily(const std::wstring &target);
    void RegisterClassification(const wchar_t *modsRoot, const wchar_t (*mods)[128],
                                const std::vector<wrg::mods::Manifest> &manifests);
    void PrepareClassification(DocumentRepository &documents);
    void ClassifyFamily(const std::string &family);
    void FinalizeClassification(MountResult &output, DocumentRepository &documents);

    std::shared_ptr<classification::ContentClassification> _classification =
        std::make_shared<classification::ContentClassification>();
    std::unique_ptr<EffectiveBaseline> _stockOnly;
    std::wstring _gameDirectory;
    std::unique_ptr<wrg::mods::BaselineAdmission> _admission;
    std::string _baselineOwner;
    std::map<std::string, std::set<std::string>> _resourceKeys;
    std::map<std::string, std::map<std::string, ResourceEvidence>> _resourceEvidence;
    LockedPath _game;
    Sha256 _fingerprint;
    std::set<std::string> _owners;
    std::map<std::wstring, Input, PathLess> _inputs;
    const Input *_baseline = nullptr;
    std::unique_ptr<EffectiveBaseline> _effective;
    std::map<std::wstring, Auxiliary, PathLess> _auxiliary;
    std::vector<Target> _targets;
    std::vector<Target> _baselinePacks;
    std::map<std::string, Family> _families;
    std::vector<Location> _locations;
    TowRules _tow;
    InterfaceRules _interface;
};

}

#include "MountClassification.h"
#include "MountResources.h"
