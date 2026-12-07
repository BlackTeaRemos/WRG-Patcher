#pragma once

namespace wrg::ndf {

inline void MountPreparation::CaptureResources(const LayerManifest &manifest, Location &location,
                                               const LockedPath &root) {
    for (const auto &resource : manifest.resources) {
        if (!manifest.declaredBaseline || manifest.format != 2) {
            throw std::runtime_error("Resource delta requires an admitted dependent baseline");
        }
        const auto key = LayerPath::Lower(resource.member);
        if (key.ends_with(".ndfbin") ||
            (_families.contains(resource.family) && _families.at(resource.family).routes.contains(key))) {
            throw std::runtime_error("Resource delta collides with a semantic NDF document");
        }
        if (const auto native = location.native.find(resource.family);
            native != location.native.end() && native->second->archive->Entries().contains(key)) {
            throw std::runtime_error("Resource delta duplicates a full native member in the same mod");
        }
        const auto path = LayerPath::Child(location.directory, resource.delta);
        auto file = std::make_shared<ArchiveFile>(path);
        file->RequireInside(root);
        const auto digest = file->Digest();
        auto &entries = location.resources[resource.family];
        if (!entries.emplace(key, ResourceInput{resource.member, file, manifest.declaredBaseline->Identity()}).second) {
            throw std::runtime_error("Duplicate resource delta target");
        }
        _resourceKeys[resource.family].insert(key);
        if (!resource.family.ends_with(".spk")) {
            _families.try_emplace(resource.family);
        }
        __Fingerprint("resource-delta-v1");
        __Fingerprint(resource.family);
        __Fingerprint(key);
        __Fingerprint(digest);
        _classification->Input(path, digest);
        _classification->Retain(file);
    }
}

inline void MountPreparation::PrepareResourceInputs() {
    const auto &inventory = _effective ? *_effective : *_stockOnly;
    for (const auto &[family, keys] : _resourceKeys) {
        std::vector<std::wstring> paths;
        if (family.ends_with(".spk")) {
            const auto stock = LayerPath::Child(_gameDirectory, family);
            if (LockedPath::Exists(stock)) {
                paths.push_back(stock);
            }
            const auto selected = inventory.Resolve(wrg::mods::MetadataFile::Wide(LayerPath::Member(family)));
            if (!selected.empty()) {
                paths.push_back(selected);
            }
        } else {
            paths = inventory.StockArchives(family);
            const auto selected = inventory.Archives(family);
            paths.insert(paths.end(), selected.begin(), selected.end());
        }
        std::set<std::wstring, PathLess> seen;
        for (const auto &path : paths) {
            if (!seen.insert(path).second) {
                continue;
            }
            const auto [lease, digest] = Pin(path);
            __Fingerprint("resource-parent-input");
            __Fingerprint(family);
            __Fingerprint(digest);
        }
    }
}

inline std::optional<std::vector<std::uint8_t>> MountPreparation::ResourceBase(const std::string &family,
                                                                               const std::string &key, bool pristine) {
    const auto &inventory = _effective ? *_effective : *_stockOnly;
    if (family.ends_with(".spk")) {
        const auto path = pristine ? LayerPath::Child(_gameDirectory, family)
                                   : inventory.Resolve(wrg::mods::MetadataFile::Wide(LayerPath::Member(family)));
        if (path.empty()) {
            return std::nullopt;
        }
        const auto input = _auxiliary.find(path);
        if (input == _auxiliary.end()) {
            if (!LockedPath::Exists(path)) {
                return std::nullopt;
            }
            throw std::runtime_error("Resource baseline was not pinned before composition");
        }
        return input->second.file->Read(0, input->second.file->Length());
    }
    const auto paths = pristine ? inventory.StockArchives(family) : inventory.Archives(family);
    const bool complete = family == "NDF_Win.dat" || family.find('/') != std::string::npos;
    for (auto path = paths.rbegin(); path != paths.rend(); ++path) {
        const auto input = _inputs.find(*path);
        if (input == _inputs.end()) {
            throw std::runtime_error("Resource carrier was not pinned before composition");
        }
        const auto entry = input->second.archive->Entries().find(key);
        if (entry != input->second.archive->Entries().end()) {
            return input->second.archive->Read(entry->second);
        }
        if (complete) {
            return std::nullopt;
        }
    }
    return std::nullopt;
}

inline std::vector<std::uint8_t> MountPreparation::ResolveResource(const std::string &family, const std::string &key) {
    using Classification = classification::ContentClassification;
    const auto pristine = ResourceBase(family, key, true);
    const auto pristineDigest = pristine ? std::optional(Sha256::Digest(*pristine)) : std::nullopt;
    auto current = ResourceBase(family, key, false);
    const auto isNdf = [](std::span<const std::uint8_t> bytes) {
        return bytes.size() >= 12 && std::equal(bytes.begin(), bytes.begin() + 4, "EUG0") &&
               std::equal(bytes.begin() + 8, bytes.begin() + 12, "CNDF");
    };
    for (const auto &location : _locations) {
        if (const auto native = location.native.find(family); native != location.native.end()) {
            if (const auto entry = native->second->archive->Entries().find(key);
                entry != native->second->archive->Entries().end()) {
                current = native->second->archive->Read(entry->second);
            }
        }
        const auto resources = location.resources.find(family);
        if (resources == location.resources.end()) {
            continue;
        }
        const auto found = resources->second.find(key);
        if (found == resources->second.end()) {
            continue;
        }
        const auto &resource = found->second;
        if (current && isNdf(*current)) {
            throw std::runtime_error("Resource delta cannot alter a semantic NDF document");
        }
        const auto before = current ? std::optional(Sha256::Digest(*current)) : std::nullopt;
        const auto wire = resource.file->Read(0, resource.file->Length());
        const auto baseline = current ? std::optional(std::span<const std::uint8_t>(*current)) : std::nullopt;
        std::vector<std::uint8_t> next;
        try {
            next = wrg::mods::ResourceDelta::Apply(wire, baseline, resource.stage);
        } catch (const std::exception &error) {
            throw std::runtime_error("Resource " + family + "/" + key + " from " +
                                     wrg::mods::MetadataFile::Utf8(location.name.c_str()) + ": " + error.what());
        }
        if (isNdf(next)) {
            throw std::runtime_error("Resource delta cannot introduce a semantic NDF document");
        }
        if (before != std::optional(Sha256::Digest(next))) {
            _classification->ModEvidence(wrg::mods::MetadataFile::Utf8(location.name.c_str()),
                                         Classification::ClassifyMember(key, current ? &*current : nullptr, &next));
        }
        current = std::move(next);
    }
    if (!current) {
        throw std::runtime_error("Resource delta target has no composed result");
    }
    _resourceEvidence[family].insert_or_assign(
        key, ResourceEvidence{pristineDigest, Sha256::Digest(*current),
                              Classification::ClassifyMember(key, pristine ? &*pristine : nullptr, &*current)});
    return std::move(*current);
}

inline void MountPreparation::ComposeResources(const std::string &family, Assets &assets,
                                               VirtualDocumentStorage &storage) {
    const auto resources = _resourceKeys.find(family);
    if (resources == _resourceKeys.end()) {
        return;
    }
    for (const auto &key : resources->second) {
        auto bytes = ResolveResource(family, key);
        auto name = key;
        if (const auto existing = assets.find(key); existing != assets.end()) {
            name = existing->second.name;
        }
        const auto resource =
            storage.Admit([bytes = std::move(bytes)]() mutable { return std::move(bytes); }, {}, true);
        assets.insert_or_assign(key, ArchiveView::Asset{std::move(name), {}, nullptr, {}, {}, {}, resource});
    }
}

inline void MountPreparation::BuildOpaqueResources(const std::wstring &directory, MountResult &output) {
    using Classification = classification::ContentClassification;
    for (const auto &[family, keys] : _resourceKeys) {
        if (!family.ends_with(".spk")) {
            continue;
        }
        for (const auto &key : keys) {
            auto bytes = ResolveResource(family, key);
            const auto file = std::make_shared<MemoryVirtualFile>(std::move(bytes));
            const auto path = LayerPath::Child(directory, family);
            output.AddPack(wrg::mods::MetadataFile::Wide(LayerPath::Member(family)), path, file);
            const auto &evidence = _resourceEvidence.at(family).at(key);
            _classification->Member("@archive", family, evidence.pristine, evidence.effective,
                                    Classification::Unknown("archive.resource-delta-semantics-unresolved"));
        }
    }
}

}
