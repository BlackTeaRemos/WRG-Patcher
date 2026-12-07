#pragma once

#include "ArchiveReader.h"
#include "../../classification/ContentClassification.h"
#include "VirtualFile.h"
#include "../../../wp_util.h"
#include <string>
#include <stdexcept>
#include <algorithm>
#include <memory>
#include <vector>

namespace wrg::ndf {

class MountResult {
public:
    void SetClassification(std::shared_ptr<classification::ContentClassification> state) {
        _classification = std::move(state);
    }
    const std::shared_ptr<classification::ContentClassification> &Classification() const { return _classification; }

    void AddStockPack(std::wstring name, std::wstring path, std::shared_ptr<const VirtualFile> file) {
        __CheckPath(name, path);
        if (!file || std::any_of(_stockPacks.begin(), _stockPacks.end(),
                                 [&](const auto &pack) { return __Equal(pack.name, name); })) {
            throw std::runtime_error("Invalid or duplicate stock archive route");
        }
        _stockPacks.push_back({std::move(name), std::move(path), std::move(file)});
    }

    void SelectStockRevision() {
        _stockRevision =
            _stockRoutesComplete && !_stockPacks.empty() && _classification && _classification->StockEquivalent();
    }

    bool StockRevision() const { return _stockRevision; }

    void CompleteStockRoutes(bool complete) { _stockRoutesComplete = complete; }

    inline static constexpr const wchar_t *RuntimeNames[] = {L"towselect.rules.bin", L"interface.rules.bin"};

    void SetBaseline(std::wstring tierDirectory, unsigned int revision) {
        if (!revision) {
            throw std::runtime_error("Missing effective baseline revision");
        }
        _baselineTierDirectory = std::move(tierDirectory);
        _baselineRevision = revision;
    }

    const std::wstring &BaselineTierDirectory() const { return _baselineTierDirectory; }
    unsigned int BaselineRevision() const { return _baselineRevision; }

    void AddTarget(std::wstring name, std::wstring path, std::shared_ptr<const void> lease) {
        __CheckPath(name, path);
        if (!lease || std::any_of(_targets.begin(), _targets.end(),
                                  [&](const auto &route) { return __Equal(route.name, name); })) {
            throw std::runtime_error("Invalid or duplicate effective baseline route");
        }
        _targets.push_back({std::move(name), std::move(path), std::move(lease)});
    }

    void AddPack(std::wstring name, std::wstring path, std::shared_ptr<const VirtualFile> file) {
        __CheckPath(name, path);
        if (!file) {
            throw std::runtime_error("Missing virtual archive view");
        }
        if (std::any_of(_packs.begin(), _packs.end(), [&](const auto &pack) { return __Equal(pack.name, name); })) {
            throw std::runtime_error("Duplicate composed pack mount");
        }
        _packs.push_back({std::move(name), std::move(path), std::move(file)});
    }

    void AddTierPack(std::wstring mod, std::wstring name, std::wstring path, std::shared_ptr<const void> archive) {
        __CheckPath(name, path);
        if (!archive || name.find(L'\\') != std::wstring::npos ||
            std::any_of(_native.begin(), _native.end(),
                        [&](const auto &pack) { return __Equal(pack.mod, mod) && __Equal(pack.name, name); })) {
            throw std::runtime_error("Invalid or duplicate native tier mount");
        }
        _native.push_back({std::move(mod), std::move(name), std::move(path), std::move(archive)});
    }

    void AddRuntime(std::wstring mod, std::wstring name, std::wstring path, std::shared_ptr<const VirtualFile> file) {
        __CheckPath(name, path);
        if (!file) {
            throw std::runtime_error("Missing virtual runtime rule file");
        }
        _runtime.push_back({std::move(mod), std::move(name), std::move(path), std::move(file)});
    }

    void CompleteLinkedRoster(std::vector<std::wstring> stock, std::wstring emptyPath,
                              std::shared_ptr<const VirtualFile> emptyFile) {
        if (stock.empty() || !emptyFile) {
            throw std::runtime_error("Cannot establish the native linked archive roster");
        }
        __CheckPath(L"hollow.dat", emptyPath);
        auto append = [&](const std::wstring &name) {
            if (name.find(L'\\') == std::wstring::npos && name.size() >= 4 &&
                _wcsicmp(name.c_str() + name.size() - 4, L".dat") == 0 && !__Equal(name, L"NDF_Win.dat") &&
                std::none_of(_linkedRoster.begin(), _linkedRoster.end(),
                             [&](const auto &old) { return __Equal(old, name); })) {
                _linkedRoster.push_back(name);
            }
        };
        for (const auto &name : stock) {
            append(name);
        }
        for (const auto &pack : _native) {
            append(pack.name);
        }
        for (const auto &pack : _packs) {
            append(pack.name);
        }
        if (_linkedRoster.empty()) {
            throw std::runtime_error("Native linked archive roster is empty");
        }
        std::sort(_linkedRoster.begin(), _linkedRoster.end(),
                  [](const auto &left, const auto &right) { return _wcsicmp(left.c_str(), right.c_str()) < 0; });
        _emptyPath = std::move(emptyPath);
        _emptyFile = std::move(emptyFile);
    }

    std::shared_ptr<const VirtualFile> VirtualSource(const wchar_t *path) const {
        if (path) {
            if (_stockRevision) {
                for (const auto &pack : _stockPacks) {
                    if (_wcsicmp(pack.path.c_str(), path) == 0) {
                        return pack.file;
                    }
                }
            }
            if (_emptyFile && _wcsicmp(_emptyPath.c_str(), path) == 0) {
                return _emptyFile;
            }
            for (const auto &pack : _packs) {
                if (_wcsicmp(pack.path.c_str(), path) == 0) {
                    return pack.file;
                }
            }
            for (const auto &artifact : _runtime) {
                if (_wcsicmp(artifact.path.c_str(), path) == 0) {
                    return artifact.file;
                }
            }
        }
        return {};
    }

    bool Resolve(const wchar_t *mod, const wchar_t *name, bool highest, wchar_t *out) const {
        if (!name || !out) {
            return false;
        }
        for (const auto &pack : _packs) {
            if (__TierVisible(pack, highest) && _wcsicmp(name, pack.name.c_str()) == 0) {
                wp::copy_truncated(out, pack.path.c_str(), MAX_PATH);
                return true;
            }
        }
        if (mod) {
            for (const auto &pack : _native) {
                if (_wcsicmp(mod, pack.mod.c_str()) == 0 && _wcsicmp(name, pack.name.c_str()) == 0) {
                    wp::copy_truncated(out, pack.path.c_str(), MAX_PATH);
                    return true;
                }
            }
            if (_emptyFile && std::any_of(_linkedRoster.begin(), _linkedRoster.end(),
                                          [&](const auto &family) { return _wcsicmp(family.c_str(), name) == 0; })) {
                wp::copy_truncated(out, _emptyPath.c_str(), MAX_PATH);
                return true;
            }
        }
        return false;
    }

    int Names(const wchar_t *mod, bool highest, const wchar_t **out, int capacity) const {
        std::vector<const wchar_t *> names;
        auto append = [&](const std::wstring &name) {
            if (std::none_of(names.begin(), names.end(),
                             [&](const auto *old) { return _wcsicmp(old, name.c_str()) == 0; })) {
                names.push_back(name.c_str());
            }
        };
        for (const auto &pack : _packs) {
            if (__TierVisible(pack, highest)) {
                append(pack.name);
            }
        }
        for (const auto &pack : _native) {
            if (mod && _wcsicmp(mod, pack.mod.c_str()) == 0) {
                append(pack.name);
            }
        }
        if (mod) {
            for (const auto &family : _linkedRoster) {
                append(family);
            }
        }
        return __CopyNames(names, out, capacity);
    }

    bool ResolveRuntime(const wchar_t *mod, const wchar_t *name, wchar_t *out) const {
        for (const auto &artifact : _runtime) {
            if (_wcsicmp(artifact.mod.c_str(), mod) == 0 && _wcsicmp(artifact.name.c_str(), name) == 0) {
                wp::copy_truncated(out, artifact.path.c_str(), MAX_PATH);
                return true;
            }
        }
        return false;
    }

    bool ResolveTarget(const std::wstring &relative, wchar_t *out) const {
        if (_stockRevision) {
            for (const auto &pack : _stockPacks) {
                if (__Equal(pack.name, relative)) {
                    wp::copy_truncated(out, pack.path.c_str(), MAX_PATH);
                    return true;
                }
            }
        }
        for (const auto &pack : _packs) {
            if (pack.name.find(L'\\') != std::wstring::npos && __Equal(pack.name, relative)) {
                wp::copy_truncated(out, pack.path.c_str(), MAX_PATH);
                return true;
            }
        }
        for (const auto &route : _targets) {
            if (__Equal(route.name, relative)) {
                wp::copy_truncated(out, route.path.c_str(), MAX_PATH);
                return true;
            }
        }
        return false;
    }

    bool Directory(const std::wstring &relative) const {
        const std::wstring prefix = relative + L"\\";
        if (_stockRevision && std::any_of(_stockPacks.begin(), _stockPacks.end(),
                                          [&](const Pack &pack) { return __Under(pack.name, prefix); })) {
            return true;
        }
        return std::any_of(_packs.begin(), _packs.end(),
                           [&](const Pack &pack) { return __Under(pack.name, prefix); }) ||
               std::any_of(_targets.begin(), _targets.end(),
                           [&](const auto &route) { return __Under(route.name, prefix); });
    }

    int Entries(const std::wstring &relative, wchar_t (*out)[MAX_PATH], int capacity) const {
        const std::wstring prefix = relative + L"\\";
        std::vector<std::wstring> names;
        const auto append = [&](const std::wstring &target) {
            if (!__Under(target, prefix)) {
                return;
            }
            auto name = target.substr(prefix.size());
            const auto slash = name.find(L'\\');
            if (slash != std::wstring::npos) {
                name.resize(slash);
            }
            if (std::none_of(names.begin(), names.end(), [&](const auto &old) { return __Equal(old, name); })) {
                names.push_back(std::move(name));
            }
        };
        for (const auto &pack : _packs) {
            append(pack.name);
        }
        if (_stockRevision) {
            for (const auto &pack : _stockPacks) {
                append(pack.name);
            }
        }
        for (const auto &route : _targets) {
            append(route.name);
        }
        const auto count = static_cast<int>(names.size());
        if (out) {
            if (capacity < count) {
                return -1;
            }
            for (int index = 0; index < count; ++index) {
                wp::copy_truncated(out[index], names[index].c_str(), MAX_PATH);
            }
        }
        return count;
    }

    void RejectTierCollision(const std::wstring &parent, const std::wstring &id) const {
        const std::wstring root = L"Data\\WarGame\\PC\\";
        const auto flat = root + id;
        const auto linked = root + parent + L"\\" + id;
        const auto overlaps = [&](const std::wstring &name) {
            return __Equal(name, flat) || __Equal(name, linked) || __Under(name, flat + L"\\") ||
                   __Under(name, linked + L"\\");
        };
        for (const auto &pack : _packs) {
            if (overlaps(pack.name)) {
                throw std::runtime_error("Standalone asset route overlaps a synthetic revision tier");
            }
        }
        for (const auto &route : _targets) {
            if (overlaps(route.name)) {
                throw std::runtime_error("Baseline asset route overlaps a synthetic revision tier");
            }
        }
    }

private:
    std::shared_ptr<classification::ContentClassification> _classification;
    struct TargetRoute {
        std::wstring name;
        std::wstring path;
        std::shared_ptr<const void> lease;
    };

    struct Pack {
        std::wstring name;
        std::wstring path;
        std::shared_ptr<const VirtualFile> file;
    };

    struct NativePack {
        std::wstring mod;
        std::wstring name;
        std::wstring path;
        std::shared_ptr<const void> lease;
    };

    struct RuntimeArtifact {
        std::wstring mod;
        std::wstring name;
        std::wstring path;
        std::shared_ptr<const VirtualFile> file;
    };

    static bool __Equal(const std::wstring &left, const std::wstring &right) {
        return _wcsicmp(left.c_str(), right.c_str()) == 0;
    }

    static bool __Under(const std::wstring &name, const std::wstring &prefix) {
        return name.size() > prefix.size() && _wcsnicmp(name.c_str(), prefix.c_str(), prefix.size()) == 0;
    }

    static bool __TierVisible(const Pack &pack, bool highest) {
        return pack.name.find(L'\\') == std::wstring::npos &&
               (highest || _wcsicmp(pack.name.c_str(), L"NDF_Win.dat") == 0);
    }

    static void __CheckPath(const std::wstring &name, const std::wstring &path) {
        if (name.empty() || name.size() >= MAX_PATH || path.empty() || path.size() >= MAX_PATH) {
            throw std::runtime_error("Native mount route exceeds the game path limit");
        }
    }

    static int __CopyNames(const std::vector<const wchar_t *> &names, const wchar_t **out, int capacity) {
        const auto count = static_cast<int>(names.size());
        if (out) {
            if (capacity < count) {
                return -1;
            }
            std::copy(names.begin(), names.end(), out);
        }
        return count;
    }

    std::wstring _baselineTierDirectory;
    unsigned int _baselineRevision = 0;
    std::vector<TargetRoute> _targets;
    std::vector<Pack> _packs;
    std::vector<Pack> _stockPacks;
    bool _stockRevision = false;
    bool _stockRoutesComplete = false;
    std::vector<NativePack> _native;
    std::vector<RuntimeArtifact> _runtime;
    std::vector<std::wstring> _linkedRoster;
    std::wstring _emptyPath;
    std::shared_ptr<const VirtualFile> _emptyFile;
};

}
