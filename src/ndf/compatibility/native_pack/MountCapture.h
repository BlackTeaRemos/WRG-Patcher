#pragma once

#include "NdfOverlay.h"

namespace wrg::ndf {

inline void MountPreparation::__Capture(const std::wstring &name, const std::wstring &directory, const LockedPath &root,
               const std::vector<std::wstring> &tiers, const wrg::mods::BaselineAdmission::Entry *admission) {
    const auto manifestPath = LayerPath::Child(directory, "mod.json");
    const LockedPath metadata(manifestPath, false);
    metadata.RequireInside(root);
    _leases.push_back(std::make_shared<ArchiveFile>(manifestPath));
    const auto manifest = LayerManifest::Read(manifestPath);
    if (manifest.declaredBaseline &&
        (!admission || !admission->artifact.baseline ||
         admission->artifact.baseline->Identity() != manifest.declaredBaseline->Identity())) {
        throw std::runtime_error("Dependent NDF manifest has not passed complete parent admission");
    }
    if (manifest.declaredBaseline) {
        __Fingerprint("dependent-baseline-v1");
        __Fingerprint(manifest.declaredBaseline->Identity());
    }
    if (!_owners.insert(manifest.modId).second) {
        throw std::runtime_error("Duplicate stable NDF mod identity: " + manifest.modId);
    }
    const auto &tier = tiers.back();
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
    const auto overlayPath = LayerPath::Child(directory, manifest.overlayFile);
    std::shared_ptr<const ArchiveFile> archiveFile;
    if (admission) {
        archiveFile = admission->artifact.overlay;
        if (!archiveFile || admission->artifact.modId != manifest.modId) {
            throw std::runtime_error("NDAF archive differs from admitted layer");
        }
    } else {
        archiveFile = std::make_shared<ArchiveFile>(overlayPath);
        archiveFile->RequireInside(root);
        _leases.push_back(archiveFile);
    }
    const NdfOverlay archiveIndex(*archiveFile, manifest.modId, manifest.declaredBaseline.has_value());
    const auto archiveDigest = archiveFile->Digest();
    __Fingerprint(archiveDigest);
    const auto *baseline = __Stock(archiveIndex.baseline, "NDF_Win.dat");
    if (_baseline && _baseline->digest != baseline->digest) {
        throw std::runtime_error("Enabled mods declare different complete NDF baselines");
    }
    _baseline = baseline;
    __Fingerprint(baseline->digest);
    Location location{name, directory, tier, ruleTarget, {}};
    std::map<std::string, std::size_t> positions;
    for (const auto &path : tiers) {
        const auto leaf = std::filesystem::path(path).filename().wstring();
        const auto identifier = wrg::mods::MetadataFile::Utf8(leaf.c_str());
        positions.emplace(identifier, positions.size());
        __Fingerprint(identifier);
    }
    std::map<std::pair<std::size_t, std::string>, std::string> ordered;
    for (const auto &pack : manifest.packs) {
        const auto prefix = pack.substr(0, pack.find('/'));
        const auto found = positions.find(prefix);
        const auto index = found == positions.end() ? tiers.size() : found->second;
        const auto family = LayerPath::InventoryFamily(pack, found == positions.end() ? tierUtf8 : prefix);
        if (family == "NDF_Win.dat" && prefix != tierUtf8) {
            throw std::runtime_error("Flat resources require the final tier");
        }
        if (!ordered.emplace(std::make_pair(index, family), pack).second) {
            throw std::runtime_error("Duplicate layered native archive in one revision");
        }
    }
    for (const auto &[position, pack] : ordered) {
        const auto &family = position.second;
        const auto &archive = __Archive(LayerPath::Child(directory, pack), root);
        archive.archive->RequireAssetOnly();
        location.native.emplace(family, &archive);
        __Fingerprint(pack);
        __Fingerprint("native-pack");
        __Fingerprint(family);
        __Fingerprint(archive.digest);
        if (family.find('/') != std::string::npos) {
            _families.try_emplace(family);
        }
    }
    std::set<std::pair<std::string, std::string>> seen;
    for (const auto &document : archiveIndex.records) {
        const auto key = LayerPath::Lower(document.member);
        if (!seen.emplace(document.family, key).second) {
            throw std::runtime_error("Duplicate NDF document in layered mod: " + document.member);
        }
        const auto *carrier = __Stock(document.carrier, document.family);
        if (document.family == "NDF_Win.dat" && (!carrier || carrier->digest != baseline->digest)) {
            throw std::runtime_error("NDF document carrier differs from the complete pristine baseline");
        }
        __Fingerprint(document.family);
        __Fingerprint(document.member);
        if (carrier) {
            __Fingerprint(carrier->digest);
        } else {
            __Fingerprint("absent-pristine-container");
        }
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
            throw std::runtime_error("Semantic NDF route collides with a resource file");
        }
        DocumentRepository::LayerSource source;
        source.archive = archiveFile;
        source.offset = document.offset;
        source.payloadSize = document.payloadSize;
        source.provenanceSize = document.provenanceSize;
        source.owner = manifest.modId;
        source.format = manifest.declaredBaseline ? 2 : 1;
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

}
