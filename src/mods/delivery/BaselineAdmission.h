#pragma once

#include "BaselineArtifact.h"
#include "Manifest.h"
#include <unordered_map>

namespace wrg::mods {

class BaselineAdmission final {
public:
    struct Entry {
        BaselineArtifact::Captured artifact;
        std::string delivery;
        std::optional<BaselineDeclaration::Digest> baselineId;
        std::vector<std::string> dependencies;
    };

    BaselineAdmission(const std::wstring &modsRoot, const wchar_t (*mods)[128], const std::vector<Manifest> &manifests,
                      unsigned int revision, int baselineIndex, const std::vector<int> &layers) {
        std::vector<int> order;
        if (baselineIndex >= 0) {
            order.push_back(baselineIndex);
        }
        order.insert(order.end(), layers.begin(), layers.end());
        std::unordered_map<std::string, std::size_t> identities;
        for (const auto index : order) {
            const auto &manifest = manifests.at(index);
            Entry entry{BaselineArtifact::Capture(modsRoot + L"\\" + mods[index], manifest.Layered()),
                        manifest.Mode() == Delivery::Append    ? "append"
                        : manifest.Mode() == Delivery::Replace ? "replace"
                                                               : "layered"};
            if (entry.artifact.baseline) {
                entry.baselineId = entry.artifact.baseline->Identity();
                for (const auto &parent : entry.artifact.baseline->parents) {
                    entry.dependencies.push_back(parent.modId);
                }
            }
            if (!identities.emplace(entry.artifact.modId, _order.size()).second) {
                throw std::runtime_error("Duplicate enabled baseline dependency identity: " + entry.artifact.modId);
            }
            if (entry.artifact.baseline) {
                const auto &baseline = *entry.artifact.baseline;
                if (baseline.gameRevision != std::to_string(revision) || baseline.parents.size() != _order.size()) {
                    throw std::runtime_error(
                        "Dependent overlay requires its exact game revision and ordered parent stack");
                }
                for (std::size_t parentIndex = 0; parentIndex < _order.size(); ++parentIndex) {
                    const auto &expected = baseline.parents[parentIndex];
                    const auto &actual = _entries.at(_order[parentIndex]);
                    if (expected.modId != actual.artifact.modId || expected.delivery != actual.delivery ||
                        expected.fingerprint != actual.artifact.fingerprint ||
                        expected.formatVersion != actual.artifact.format ||
                        expected.dependencies != actual.dependencies || expected.baselineId != actual.baselineId) {
                        throw std::runtime_error("Incompatible or reordered parent " + expected.modId +
                                                 " for dependent overlay " + entry.artifact.modId);
                    }
                }
            }
            _order.push_back(index);
            _entries.emplace(index, std::move(entry));
        }
    }

    const Entry &At(int index) const { return _entries.at(index); }

private:
    std::vector<int> _order;
    std::unordered_map<int, Entry> _entries;
};

}
