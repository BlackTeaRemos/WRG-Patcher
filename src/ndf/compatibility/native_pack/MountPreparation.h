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
#include "../../composition/wire/SnapshotBinding.h"
#include "../../composition/DocumentResolver.h"
#include "../../resolution/DocumentRepository.h"
#include "../../runtime/TowRules.h"

namespace wrg::ndf {

class MountPreparation final {
public:
    static MountResult Prepare(const wchar_t *gameDirectory, const wchar_t *modsRoot, const wchar_t (*mods)[128],
                               const std::vector<wrg::mods::Manifest> &manifests, DocumentRepository &documents,
                               unsigned int baseRevision, int baselineIndex, const std::vector<int> &layers) {
        const LockedPath root(modsRoot, true);
        MountPreparation preparation(gameDirectory);
        preparation._stockRequested = baselineIndex < 0 && !layers.empty()
            && std::all_of(manifests.begin(), manifests.end(), [](const auto &manifest) {
                return manifest.StockRevision() && manifest.TierDirectories().size() == 1;
            });
        if (std::any_of(manifests.begin(), manifests.end(),
                        [](const auto &manifest) { return manifest.Dependent(); })) {
            preparation._admission = std::make_unique<wrg::mods::BaselineAdmission>(
                modsRoot, mods, manifests, baseRevision, baselineIndex, layers);
            auto retain = [&](int index) {
                const auto &captured = preparation._admission->At(index).artifact;
                for (const auto &input : captured.inputs) {
                    preparation._leases.push_back(input);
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
            preparation.CaptureBaseline(name, directory, mod, manifests.at(baselineIndex), baseRevision);
        }
        std::size_t count = 0;
        if (preparation._effective && !preparation._effective->TierDirectory().empty()) {
            count = (std::max)(std::size_t{1}, manifests.at(baselineIndex).TierDirectories().size());
        }
        for (const int index : layers) {
            const auto parts = manifests.at(index).TierDirectories().size();
            preparation._splitLayers |= parts > 1;
            count += parts;
        }
        if (layers.empty() || count > WRG_MAX_TIERS) {
            throw std::runtime_error("Invalid effective baseline and layered tier count");
        }
        for (const int index : layers) {
            const std::wstring name = mods[index];
            const std::wstring modDirectory = LayerPath::Child(modsRoot, wrg::mods::MetadataFile::Utf8(name.c_str()));
            const LockedPath mod(modDirectory, true);
            mod.RequireInside(root);
            const auto &tiers = manifests[index].TierDirectories();
            preparation.__Capture(name, modDirectory, mod, tiers,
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
        std::string binding;
    };

    struct Location {
        std::wstring name;
        std::wstring directory;
        std::wstring tier;
        std::string ruleTarget;
        std::multimap<std::string, const Input *> native;
        std::map<std::string, std::map<std::string, ResourceInput>> resources;
    };

    explicit MountPreparation(std::wstring directory)
        : _gameDirectory(std::move(directory)), _game(_gameDirectory, true) {
        __Fingerprint("wrg-native-ndf-view-3");
    }

#include "MountInputs.inl"

    void CaptureBaseline(const std::wstring &name, const std::wstring &directory, const LockedPath &root,
                         const wrg::mods::Manifest &manifest, unsigned int baseRevision);
    void CaptureRules(const Location &location, const LockedPath &root);

    void __Capture(const std::wstring &name, const std::wstring &directory, const LockedPath &root,
                   const std::vector<std::wstring> &tiers, const wrg::mods::BaselineAdmission::Entry *admission = nullptr);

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
            const auto [first, last] = location.native.equal_range(family);
            for (auto current = first; current != last; ++current) {
                result.push_back(current->second);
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

    MountResult __Build(const std::wstring &modsRoot, DocumentRepository &documents, unsigned int baseRevision);
    void __Rules(const std::wstring &directory, const ArchiveView &ndf, MountResult &output);

    void CaptureResources(const LayerManifest &manifest, Location &location, const LockedPath &root);
    void PrepareResourceInputs();
    std::optional<std::vector<std::uint8_t>> ResourceBase(const std::string &family, const std::string &key);
    std::vector<std::uint8_t> ResolveResource(const std::string &family, const std::string &key);
    void ComposeResources(const std::string &family, Assets &assets, VirtualDocumentStorage &storage);
    void BuildOpaqueResources(const std::wstring &directory, MountResult &output);

    bool _splitLayers = false;
    bool _stockRequested = false;
    std::vector<std::shared_ptr<const void>> _leases;
    std::unique_ptr<EffectiveBaseline> _stockOnly;
    std::wstring _gameDirectory;
    std::unique_ptr<wrg::mods::BaselineAdmission> _admission;
    std::string _baselineOwner;
    std::map<std::string, std::set<std::string>> _resourceKeys;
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
};

}

#include "MountResources.h"
#include "MountCapture.h"
#include "MountPublication.h"
#include "MountBaseline.h"
