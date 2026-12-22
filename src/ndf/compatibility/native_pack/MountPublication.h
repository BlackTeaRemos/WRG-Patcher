#pragma once

namespace wrg::ndf {

inline MountResult MountPreparation::__Build(const std::wstring &modsRoot, DocumentRepository &documents, unsigned int baseRevision) {
    const PreparationMetrics::Scope stage(L"mount-preparation");
    documents.Cache(LayerPath::Child(modsRoot, ".ndf-cache"));
    if (!_effective && (_stockRequested || !_resourceKeys.empty())) {
        _stockOnly = std::make_unique<EffectiveBaseline>(
            _gameDirectory, L"", wrg::mods::Delivery::Replace, baseRevision);
    }
    _families["NDF_Win.dat"].carrier = _baseline;
    bool stockRoutingAvailable = _stockRequested;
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
        if (!stockRoutingAvailable) {
            break;
        }
        try {
            const auto target = _stockOnly->StockTarget(family);
            const auto terminal = LayerPath::Child(_gameDirectory, wrg::mods::MetadataFile::Utf8(target.c_str()));
            if (!LockedPath::Exists(terminal)) {
                if (family == "NDF_Win.dat") {
                    stockRoutingAvailable = false;
                }
                continue;
            }
            const auto &input = __Archive(terminal, _game);
            if (family == "NDF_Win.dat" && (!_baseline || _baseline->digest != input.digest)) {
                stockRoutingAvailable = false;
                break;
            }
            __Fingerprint("stock-route-input");
            __Fingerprint(family);
            __Fingerprint(input.digest);
        } catch (const std::exception &) {
            stockRoutingAvailable = false;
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
    const auto directory = LayerPath::Child(modsRoot, ".virtual-ndf/" + fingerprint);
    MountResult output;
    output.SetBaseline(_effective ? _effective->TierDirectory() : std::wstring{},
                       _effective ? _effective->Revision() : baseRevision);
    if (_effective) {
        for (const auto &pack : _baselinePacks) {
            output.AddTierPack(std::filesystem::path(pack.path).parent_path().wstring(),
                               pack.name, pack.path, pack.lease);
        }
    }
    for (const auto &location : _locations) {
        for (const auto &[family, input] : location.native) {
            if (family.find('/') == std::string::npos) {
                const auto tier = std::filesystem::path(input->path).parent_path().wstring();
                output.AddTierPack(tier, wrg::mods::MetadataFile::Wide(family), input->path, input->archive);
                if (_splitLayers && family != "NDF_Win.dat" && _families.contains(family) &&
                    _wcsicmp(tier.c_str(), _locations.back().tier.c_str()) == 0) {
                    output.RequireCompositionTier();
                }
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
        // Keep split linked archives physically separate
        if (!_splitLayers || main || standalone) {
            for (auto overlay : native.at(family)) {
                __Add(assets, overlay->archive);
            }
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
                const auto target = _stockOnly->StockTarget(family);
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
            const auto target = _stockOnly->StockTarget(family);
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
    for (const auto &entry : _inputs) {
        _leases.push_back(entry.second.archive);
    }
    for (const auto &entry : _auxiliary) {
        _leases.push_back(entry.second.file);
    }
    output.RetainInputs(std::move(_leases));
    output.CompleteStockRoutes(stockRoutingAvailable);
    if (_stockRequested && !output.StockRevision()) {
        wrg_log(L"NDF-STOCK-UNAVAILABLE", _gameDirectory.c_str(),
                L"no complete stock route candidate; retaining the admitted synthetic mount");
    }
    wrg_log(L"NDF-VIRTUAL-MOUNT", wrg::mods::MetadataFile::Wide(fingerprint).c_str(), directory.c_str());
    return output;
}

inline void MountPreparation::__Rules(const std::wstring &directory, const ArchiveView &ndf, MountResult &output) {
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

}
