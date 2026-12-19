#pragma once

#include "ArchiveFile.h"
#include "../../../internal.h"
#include "LayerPath.h"
#include "../../../mods/delivery/Manifest.h"
#include <filesystem>
#include <limits>
#include <map>
#include <set>
#include <sstream>
#include <vector>

namespace wrg::ndf {

class EffectiveBaseline final {
public:
    struct Route {
        std::wstring target;
        std::wstring path;
    };

    EffectiveBaseline(const std::wstring &gameDirectory, const std::wstring &modDirectory, wrg::mods::Delivery mode,
                      unsigned int baseRevision)
        : _gameDirectory(gameDirectory), _root(modDirectory), _baseRevision(baseRevision), _revision(baseRevision) {
        if (!baseRevision || mode == wrg::mods::Delivery::Layered) {
            throw std::runtime_error("Invalid effective baseline revision or delivery");
        }
        const LockedPath game(gameDirectory, true);
        Capture(gameDirectory, L"Data", game, _stock, true);
        if (LockedPath::Exists(gameDirectory + L"\\Maps")) {
            Capture(gameDirectory, L"Maps", game, _stock, true);
        }
        if (!modDirectory.empty()) {
            const LockedPath mod(modDirectory, true);
            RejectLegacy(mod);
            Capture(modDirectory, {}, mod, _files, false);
        }
        BuildChain();
        _resolved = _stock;
        for (const auto &[target, path] : _stock) {
            const auto selected = Select(target);
            if (!selected.empty()) {
                AddRoute(target, selected);
            }
        }
        for (const auto &[target, path] : _files) {
            if (ContentPath(target)) {
                AddRoute(target, Select(target));
            }
        }
        if (mode == wrg::mods::Delivery::Append) {
            CaptureTier();
            if (!_tierDirectory.empty()) {
                if (baseRevision == (std::numeric_limits<unsigned int>::max)()) {
                    throw std::runtime_error("Append baseline revision overflows");
                }
                ++_revision;
            }
        }
        for (const auto &[target, path] : _resolved) {
            if (Equal(std::filesystem::path(target).parent_path().wstring(), _chain.back()) && IsDat(target) &&
                !Equal(std::filesystem::path(target).filename().wstring(), L"NDF_Win.dat")) {
                AddName(_linkedRoster, std::filesystem::path(target).filename().wstring());
            }
        }
        for (const auto &pack : _tierPacks) {
            if (IsDat(pack.target) && !Equal(pack.target, L"NDF_Win.dat")) {
                AddName(_linkedRoster, pack.target);
            }
        }
        if (_linkedRoster.empty()) {
            throw std::runtime_error("Effective baseline has no linked archive roster");
        }
    }

    std::vector<std::wstring> StockArchives(const std::string &family) const {
        const auto canonical = LayerPath::Family(family);
        const auto leaf = wrg::mods::MetadataFile::Wide(LayerPath::Member(canonical));
        std::vector<std::wstring> result;
        const auto append = [&](const std::wstring &target) {
            const auto found = _stock.find(target);
            if (found != _stock.end()) {
                result.push_back(found->second);
            }
        };
        if (canonical.find('/') != std::string::npos) {
            append(leaf);
        } else if (canonical == "NDF_Win.dat") {
            append(L"Data\\WarGame\\PC\\" + std::to_wstring(_baseRevision) + L"\\NDF_Win.dat");
        } else {
            for (const auto &directory : _chain) {
                append(directory + L"\\" + leaf);
            }
        }
        return result;
    }

    std::wstring StockTarget(const std::string &family) const {
        const auto canonical = LayerPath::Family(family);
        const auto leaf = wrg::mods::MetadataFile::Wide(LayerPath::Member(canonical));
        if (canonical.find('/') != std::string::npos) {
            return leaf;
        }
        if (canonical == "NDF_Win.dat") {
            return L"Data\\WarGame\\PC\\" + std::to_wstring(_baseRevision) + L"\\NDF_Win.dat";
        }
        return _chain.back() + L"\\" + leaf;
    }

    struct ContentSource {
        std::string container;
        std::wstring source;
        bool physical;
    };

    std::vector<ContentSource> ContentInventory() const {
        std::set<std::string> families;
        std::set<std::string> opaque;
        for (const auto &[target, source] : _resolved) {
            auto path = LayerPath::Lower(LayerPath::Relative(wrg::mods::MetadataFile::Utf8(target.c_str())));
            if (!path.starts_with("data/wargame/pc/") && !path.starts_with("maps/wargame/pc/")) {
                continue;
            }
            if (path.ends_with(".spk")) {
                opaque.insert(path);
                continue;
            }
            const std::string prefix = "data/wargame/pc/";
            if (path.starts_with(prefix)) {
                const auto tail = path.substr(prefix.size());
                const auto slash = tail.find_last_of('/');
                if (slash != std::string::npos &&
                    tail.substr(0, slash).find_first_not_of("0123456789/") == std::string::npos) {
                    path = tail.substr(slash + 1);
                }
            }
            families.insert(LayerPath::Family(std::move(path)));
        }
        for (const auto &pack : _tierPacks) {
            if (IsDat(pack.target)) {
                families.insert(LayerPath::Family(wrg::mods::MetadataFile::Utf8(pack.target.c_str())));
            }
        }
        std::vector<ContentSource> result;
        for (const auto &family : families) {
            for (const auto &source : Archives(family)) {
                result.push_back({LayerPath::Lower(family), source, !_root.empty() && Under(source, _root)});
            }
        }
        for (const auto &family : opaque) {
            const auto source = Resolve(wrg::mods::MetadataFile::Wide(LayerPath::Member(family)));
            if (!source.empty()) {
                result.push_back({family, source, !_root.empty() && Under(source, _root)});
            }
        }
        return result;
    }

    const std::wstring &Root() const noexcept { return _root; }
    const std::wstring &TierDirectory() const noexcept { return _tierDirectory; }
    unsigned int Revision() const noexcept { return _revision; }
    const std::vector<Route> &Routes() const noexcept { return _routes; }
    const std::vector<Route> &TierPacks() const noexcept { return _tierPacks; }
    const std::vector<std::wstring> &LinkedRoster() const noexcept { return _linkedRoster; }

    std::wstring Resolve(std::wstring gameRelative) const {
        std::replace(gameRelative.begin(), gameRelative.end(), L'/', L'\\');
        const auto found = _resolved.find(gameRelative);
        return found == _resolved.end() ? std::wstring{} : found->second;
    }

    std::vector<std::wstring> Archives(const std::string &family) const {
        const auto canonical = LayerPath::Family(family);
        const auto leaf = wrg::mods::MetadataFile::Wide(LayerPath::Member(canonical));
        std::vector<std::wstring> result;
        auto append = [&](std::wstring path) {
            if (!path.empty() && (result.empty() || !Equal(result.back(), path))) {
                result.push_back(std::move(path));
            }
        };
        if (canonical.find('/') != std::string::npos) {
            append(Resolve(leaf));
            return result;
        }
        if (canonical == "NDF_Win.dat") {
            append(!_tierDirectory.empty()
                       ? _tierDirectory + L"\\NDF_Win.dat"
                       : Resolve(L"Data\\WarGame\\PC\\" + std::to_wstring(_baseRevision) + L"\\NDF_Win.dat"));
            if (result.empty()) {
                throw std::runtime_error("Effective baseline has no complete NDF archive");
            }
            return result;
        }
        for (const auto &directory : _chain) {
            append(Resolve(directory + L"\\" + leaf));
        }
        for (const auto &pack : _tierPacks) {
            if (Equal(pack.target, leaf)) {
                append(pack.path);
            }
        }
        return result;
    }

private:
    struct Less {
        bool operator()(const std::wstring &left, const std::wstring &right) const {
            return _wcsicmp(left.c_str(), right.c_str()) < 0;
        }
    };

    using Inventory = std::map<std::wstring, std::wstring, Less>;

    static bool Equal(const std::wstring &left, const std::wstring &right) {
        return _wcsicmp(left.c_str(), right.c_str()) == 0;
    }

    static bool Under(const std::wstring &path, const std::wstring &prefix) {
        return path.size() > prefix.size() && _wcsnicmp(path.c_str(), prefix.c_str(), prefix.size()) == 0 &&
               path[prefix.size()] == L'\\';
    }

    static bool ContentPath(const std::wstring &path) { return Under(path, L"Data") || Under(path, L"Maps"); }

    static bool IsDat(const std::wstring &path) {
        return Equal(std::filesystem::path(path).extension().wstring(), L".dat");
    }

    static bool IsArchive(const std::wstring &path) {
        return IsDat(path) || Equal(std::filesystem::path(path).extension().wstring(), L".spk");
    }

    static bool Numeric(const std::wstring &value) {
        return !value.empty() && value.find_first_not_of(L"0123456789") == std::wstring::npos;
    }

    static void AddName(std::vector<std::wstring> &names, const std::wstring &name) {
        if (std::none_of(names.begin(), names.end(), [&](const auto &old) { return Equal(old, name); })) {
            names.push_back(name);
        }
    }

    void Capture(const std::wstring &rootPath, const std::wstring &relative, const LockedPath &root, Inventory &files,
                 bool stock, unsigned depth = 0) {
        if (depth > 64) {
            throw std::runtime_error("Baseline archive inventory nesting is excessive");
        }
        const auto path = relative.empty() ? rootPath : rootPath + L"\\" + relative;
        const LockedPath directory(path, true);
        if (!relative.empty()) {
            directory.RequireInside(root);
        }
        if (stock) {
            _directories.insert(relative);
        }
        for (const auto &entry : std::filesystem::directory_iterator(path)) {
            const auto name = entry.path().filename().wstring();
            const auto target = relative.empty() ? name : relative + L"\\" + name;
            const DWORD attributes = GetFileAttributesW(entry.path().c_str());
            if (attributes == INVALID_FILE_ATTRIBUTES || (attributes & FILE_ATTRIBUTE_REPARSE_POINT)) {
                throw std::runtime_error("Baseline content inventory contains an unavailable or redirected path");
            }
            if (attributes & FILE_ATTRIBUTE_DIRECTORY) {
                Capture(rootPath, target, root, files, stock, depth + 1);
            } else if (IsArchive(target)) {
                if (entry.path().wstring().size() >= MAX_PATH || target.size() >= MAX_PATH) {
                    throw std::runtime_error("Baseline archive path exceeds the native limit");
                }
                LayerPath::Relative(wrg::mods::MetadataFile::Utf8(target.c_str()));
                if (!files.emplace(target, entry.path().wstring()).second) {
                    throw std::runtime_error("Baseline content has ambiguous case-insensitive archive paths");
                }
            }
        }
    }

    void BuildChain() {
        const std::wstring prefix = L"Data\\WarGame\\PC\\";
        std::wstring revision = std::to_wstring(_baseRevision);
        std::set<std::wstring, Less> seen;
        for (;;) {
            if (!seen.insert(revision).second) {
                throw std::runtime_error("Stock archive predecessor chain contains a cycle");
            }
            std::wstring linked;
            std::wstring predecessor;
            for (const auto &directory : _directories) {
                if (!Under(directory, L"Data\\WarGame\\PC")) {
                    continue;
                }
                const auto tail = directory.substr(prefix.size());
                const auto slash = tail.find(L'\\');
                if (slash == std::wstring::npos || tail.find(L'\\', slash + 1) != std::wstring::npos ||
                    !Equal(tail.substr(slash + 1), revision) || !Numeric(tail.substr(0, slash))) {
                    continue;
                }
                if (!linked.empty()) {
                    throw std::runtime_error("Ambiguous linked stock revision predecessor");
                }
                linked = directory;
                predecessor = tail.substr(0, slash);
            }
            if (linked.empty()) {
                const auto flat = prefix + revision;
                if (!_directories.contains(flat)) {
                    throw std::runtime_error("Stock archive predecessor chain has no root");
                }
                _chain.push_back(flat);
                break;
            }
            _chain.push_back(std::move(linked));
            revision = std::move(predecessor);
        }
        std::reverse(_chain.begin(), _chain.end());
    }

    std::wstring Select(const std::wstring &target) const {
        const auto full = _gameDirectory + L"\\" + target;
        std::vector<std::size_t> starts{0};
        for (std::size_t index = 0; index < full.size(); ++index) {
            if (full[index] == L'\\' || full[index] == L'/') {
                starts.push_back(index + 1);
            }
        }
        const auto first = starts.size() > 6 ? starts.size() - 6 : 0;
        for (std::size_t index = first; index < starts.size(); ++index) {
            const auto found = _files.find(full.substr(starts[index]));
            if (found != _files.end()) {
                return found->second;
            }
        }
        return {};
    }

    void AddRoute(const std::wstring &target, const std::wstring &path) {
        if (path.empty()) {
            throw std::runtime_error("Baseline inventory route cannot be resolved");
        }
        if (const auto existing = _resolved.find(target);
            existing != _resolved.end() && Equal(existing->second, path)) {
            return;
        }
        _resolved.insert_or_assign(target, path);
        _routes.push_back({target, path});
    }

    void CaptureTier() {
        std::wstring tier;
        for (const auto &[relative, path] : _files) {
            const auto slash = relative.find(L'\\');
            if (slash == std::wstring::npos || relative.find(L'\\', slash + 1) != std::wstring::npos ||
                relative.front() == L'.' || !Equal(relative.substr(slash + 1), L"NDF_Win.dat")) {
                continue;
            }
            if (!tier.empty()) {
                throw std::runtime_error("Append baseline has multiple possible tier directories");
            }
            tier = relative.substr(0, slash);
        }
        if (tier.empty()) {
            return;
        }
        _tierDirectory = _root + L"\\" + tier;
        for (const auto &[relative, path] : _files) {
            if (Under(relative, tier) && relative.find(L'\\', tier.size() + 1) == std::wstring::npos) {
                _tierPacks.push_back({relative.substr(tier.size() + 1), path});
            }
        }
    }

    static std::string Trim(std::string value) {
        const auto begin = value.find_first_not_of(" \t\r\n");
        if (begin == std::string::npos) {
            return {};
        }
        const auto end = value.find_last_not_of(" \t\r\n");
        value = value.substr(begin, end - begin + 1);
        if (value.size() >= 2 && value.front() == '"' && value.back() == '"') {
            value = value.substr(1, value.size() - 2);
        }
        return value;
    }

    void RejectLegacy(const LockedPath &root) const {
        const auto overlayDirectory = _root + L"\\overlays";
        if (LockedPath::Exists(overlayDirectory)) {
            const LockedPath directory(overlayDirectory, true);
            directory.RequireInside(root);
            for (const auto &entry : std::filesystem::directory_iterator(overlayDirectory)) {
                if (!Equal(entry.path().extension().wstring(), L".ovl")) {
                    continue;
                }
                const ArchiveFile file(entry.path().wstring());
                file.RequireInside(directory);
                if (file.Length() >= 4 && composition::ByteReader(file.Read(0, 4)).Word() != 0) {
                    throw std::runtime_error("Layered baseline cannot include legacy byte overlays");
                }
            }
        }
        const auto manifestPath = _root + L"\\patcher.toml";
        if (!LockedPath::Exists(manifestPath)) {
            return;
        }
        const ArchiveFile file(manifestPath);
        file.RequireInside(root);
        if (file.Length() > 1024 * 1024) {
            throw std::runtime_error("Baseline patcher manifest exceeds the input limit");
        }
        const auto bytes = file.Read(0, file.Length());
        std::istringstream lines(std::string(bytes.begin(), bytes.end()));
        std::string required;
        std::string block;
        std::string tail;
        std::string source;
        bool position = false;
        bool gateChecked = false;
        bool gate = true;
        auto check = [&]() {
            if (gate && !tail.empty() && !source.empty() && (block == "redirect" || (block == "overlay" && position))) {
                throw std::runtime_error("Layered baseline cannot include legacy patcher redirects or byte overlays");
            }
        };
        std::string line;
        while (std::getline(lines, line)) {
            line = Trim(std::move(line));
            if (line.empty() || line.front() == '#') {
                continue;
            }
            if (line.front() == '[') {
                if (!gateChecked) {
                    gateChecked = true;
                    gate = wrg_version_matches(required.c_str()) != 0;
                }
                check();
                block = line.starts_with("[[redirect]]")  ? "redirect"
                        : line.starts_with("[[overlay]]") ? "overlay"
                                                          : "";
                tail.clear();
                source.clear();
                position = false;
                continue;
            }
            const auto separator = line.find('=');
            if (separator == std::string::npos) {
                continue;
            }
            const auto key = Trim(line.substr(0, separator));
            const auto value = Trim(line.substr(separator + 1));
            if (!gateChecked && block.empty() && key == "requires_version") {
                required = value;
            } else if (key == "tail") {
                tail = value;
            } else if (key == "file") {
                source = value;
            } else if (key == "offset" || (key == "inner" && !value.empty())) {
                position = true;
            }
        }
        check();
    }

    std::wstring _gameDirectory;
    std::wstring _root;
    unsigned int _baseRevision;
    unsigned int _revision;
    Inventory _stock;
    Inventory _files;
    Inventory _resolved;
    std::set<std::wstring, Less> _directories;
    std::vector<std::wstring> _chain;
    std::vector<Route> _routes;
    std::vector<Route> _tierPacks;
    std::vector<std::wstring> _linkedRoster;
    std::wstring _tierDirectory;
};

}
