#pragma once

namespace wrg::ndf {

inline void MountPreparation::CaptureBaseline(const std::wstring &name, const std::wstring &directory, const LockedPath &root,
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

inline void MountPreparation::CaptureRules(const Location &location, const LockedPath &root) {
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

}
