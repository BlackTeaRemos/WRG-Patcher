#pragma once

#include "../../mods/delivery/Manifest.h"
#include "../compatibility/native_pack/MountPreparation.h"
#include <vector>
#include <atomic>
#include "../resolution/DocumentRepository.h"
#include "../resolution/PreparationMemory.h"
#include "../resolution/RuntimeBuffer.h"

namespace wrg::ndf {

class Runtime {
public:
    static Runtime &Instance() {
        static Runtime *runtime = new Runtime();
        return *runtime;
    }

    Runtime(const Runtime &) = delete;
    Runtime &operator=(const Runtime &) = delete;

    void Prepare(const wchar_t *gameDirectory, const wchar_t *modsRoot, const wchar_t (*mods)[128], int count) {
        if (_prepared.load(std::memory_order_acquire)) {
            throw std::logic_error("NDF runtime is already prepared");
        }
        if (count < 0 || count > WRG_MAX_MODS || (count && !mods)) {
            throw std::runtime_error("Invalid enabled mod count");
        }
        _gameDirectory = gameDirectory;
        for (int index = 0; index < count; ++index) {
            auto manifest = wrg::mods::Manifest::Read(std::wstring(modsRoot) + L"\\" + mods[index]);
            if (manifest.Layered()) {
                _layers.push_back(index);
            } else if (_baselineIndex >= 0) {
                throw std::runtime_error("Enable at most one append or replace baseline");
            } else {
                _baselineIndex = index;
            }
            _mods.push_back(std::move(manifest));
            _names.emplace_back(mods[index]);
        }
        if (_layers.empty()) {
            _result = MountPreparation::InspectStandalone(gameDirectory, modsRoot, mods, _mods);
            _prepared.store(true, std::memory_order_release);
            return;
        }
        if (LayerCount() > WRG_MAX_TIERS) {
            throw std::runtime_error("The enabled layered mod count exceeds the patcher tier limit");
        }
        wrg_log(L"NDF-RUNTIME-PREPARE", gameDirectory, nullptr);
        _result = MountPreparation::Prepare(gameDirectory, modsRoot, mods, _mods, _documents, wrg_revision_base(),
                                            _baselineIndex, _layers);
        PreparationMemory::ReleaseCaches();
        if (TierCount() > WRG_MAX_TIERS) {
            throw std::runtime_error("The admitted append baseline and layers exceed the patcher tier limit");
        }
        for (const wchar_t *artifactName : MountResult::RuntimeNames) {
            bool required = false;
            wchar_t resolved[MAX_PATH];
            for (int index = 0; index < count; ++index) {
                std::wstring source = std::wstring(modsRoot) + L"\\" + mods[index] + L"\\" + artifactName;
                required |= GetFileAttributesW(source.c_str()) != INVALID_FILE_ATTRIBUTES ||
                            _result.ResolveRuntime(mods[index], artifactName, resolved);
            }
            for (int index = 0; required && index < count; ++index) {
                if (!_result.ResolveRuntime(mods[index], artifactName, resolved)) {
                    throw std::runtime_error("NDF runtime omitted enabled mod runtime rules");
                }
            }
        }
        _layered = true;
        _prepared.store(true, std::memory_order_release);
    }

    void ObserveExtension(const std::wstring &directory, const std::string &hash) {
        if (const auto &state = _result.Classification()) {
            state->Extension(directory, hash);
        }
    }

    void ObserveNation(const std::string &code, const std::string &source, const std::wstring &owner) {
        if (const auto &state = _result.Classification()) {
            state->Nation(code, source, owner);
        }
    }

    void PublishClassification() {
        const auto &state = _result.Classification();
        if (!state) {
            throw std::runtime_error("Missing runtime classification admission");
        }
        state->Seal();
        _result.SelectStockRevision();
        if (_layered && state->StockEquivalent() && !_result.StockRevision()) {
            wrg_log(L"NDF-STOCK-UNAVAILABLE", _gameDirectory.c_str(),
                    L"no complete stock route candidate; retaining the admitted synthetic mount");
        }
        _classificationReady.store(true, std::memory_order_release);
        wrg_log(L"MOD-CLASSIFICATION", wrg::mods::MetadataFile::Wide(state->Summary()).c_str(), nullptr);
    }

    int ReadClassification(WrgNdfBuffer *output) const {
        if (!output) {
            return WRG_NDF_ERROR;
        }
        *output = {};
        if (!_classificationReady.load(std::memory_order_acquire)) {
            return WRG_NDF_NOT_FOUND;
        }
        try {
            const auto &json = _result.Classification()->Json();
            return RuntimeBuffer::Write(*output, WRG_NDF_OK,
                                        {reinterpret_cast<const std::uint8_t *>(json.data()), json.size()});
        } catch (const std::exception &error) {
            return RuntimeBuffer::Error(*output, error.what());
        } catch (...) {
            return RuntimeBuffer::Error(*output, "Runtime classification read failed");
        }
    }

    int ReadDocument(const WrgNdfWideSpan *pack, const WrgNdfWideSpan *member, WrgNdfBuffer *output) const {
        if (!output) {
            return WRG_NDF_ERROR;
        }
        *output = {};
        if (!_prepared.load(std::memory_order_acquire)) {
            return WRG_NDF_NOT_FOUND;
        }
        try {
            const auto document = _documents.ReadShared(pack, member);
            return document ? RuntimeBuffer::Write(*output, WRG_NDF_OK, **document) : WRG_NDF_NOT_FOUND;
        } catch (const std::exception &error) {
            return RuntimeBuffer::Error(*output, error.what());
        } catch (...) {
            return RuntimeBuffer::Error(*output, "NDF route read failed");
        }
    }

    std::optional<std::shared_ptr<const DocumentRepository::Bytes>> Document(const WrgNdfWideSpan *family,
                                                                             const WrgNdfWideSpan *member) const {
        return _prepared.load(std::memory_order_acquire) ? _documents.ReadShared(family, member) : std::nullopt;
    }

    bool Active() const { return _layered; }

    wrg::mods::Delivery Mode(int index) const { return _mods.at(static_cast<std::size_t>(index)).Mode(); }

    int BaselineIndex() const { return _baselineIndex; }

    const std::vector<int> &LayerIndices() const { return _layers; }

    int LayerCount() const { return static_cast<int>(_layers.size()); }

    bool StockRevision() const { return _layered && _result.StockRevision(); }

    int TierCount() const {
        if (StockRevision()) {
            return 0;
        }
        return LayerCount() + (_result.BaselineTierDirectory().empty() ? 0 : 1);
    }

    unsigned int BaselineRevision() const { return _result.BaselineRevision(); }

    const wchar_t *TierDirectory(int index) const {
        if (_layered && index == _baselineIndex) {
            return _result.BaselineTierDirectory().c_str();
        }
        return _mods.at(static_cast<std::size_t>(index)).TierDirectory().c_str();
    }

    bool Resolve(int index, const wchar_t *name, bool highest, wchar_t *out) const {
        return _layered && _result.Resolve(_names.at(static_cast<std::size_t>(index)).c_str(), name, highest, out);
    }

    int Names(int index, bool highest, const wchar_t **out, int capacity) const {
        return _layered ? _result.Names(_names.at(static_cast<std::size_t>(index)).c_str(), highest, out, capacity) : 0;
    }

    void RejectTierCollision(const wchar_t *parent, const wchar_t *id) const {
        if (_layered) {
            _result.RejectTierCollision(parent, id);
        }
    }

    std::shared_ptr<const VirtualFile> VirtualSource(const wchar_t *path) const {
        return _layered ? _result.VirtualSource(path) : nullptr;
    }

    bool ResolveTarget(const wchar_t *name, wchar_t *out) const {
        std::wstring relative;
        if (!_layered || !RelativePath(name, relative)) {
            return false;
        }
        if (_result.ResolveTarget(relative, out)) {
            return true;
        }
        const auto logicalPath = _gameDirectory + L"\\" + relative;
        if (_result.VirtualSource(logicalPath.c_str())) {
            wp::copy_truncated(out, logicalPath.c_str(), MAX_PATH);
            return true;
        }
        for (std::size_t index = 0; index < _mods.size(); ++index) {
            for (const wchar_t *artifactName : MountResult::RuntimeNames) {
                std::wstring source = L"mods\\" + _names[index] + L"\\" + artifactName;
                if (_wcsicmp(relative.c_str(), source.c_str()) == 0) {
                    return _result.ResolveRuntime(_names[index].c_str(), artifactName, out);
                }
            }
            if (!_mods[index].Layered()) {
                continue;
            }
            std::wstring ndfSource;
            RelativePath((_mods[index].TierDirectory() + L"\\NDF_Win.dat").c_str(), ndfSource);
            if (_wcsicmp(relative.c_str(), ndfSource.c_str()) == 0) {
                return _result.Resolve(nullptr, L"NDF_Win.dat", true, out);
            }
        }
        return false;
    }

    bool DataPath(const wchar_t *name) const {
        std::wstring relative;
        return RelativePath(name, relative) && IsRoot(relative, L"Data\\WarGame\\PC");
    }

    bool Directory(const wchar_t *name) const {
        std::wstring relative;
        return _layered && RelativePath(name, relative) && _result.Directory(relative);
    }

    int Entries(const wchar_t *name, wchar_t (*names)[MAX_PATH], int capacity) const {
        std::wstring relative;
        return _layered && RelativePath(name, relative) ? _result.Entries(relative, names, capacity) : 0;
    }

    static bool IsRoot(const std::wstring &path, const wchar_t *root) {
        const auto length = wcslen(root);
        return path.size() >= length && _wcsnicmp(path.c_str(), root, length) == 0 &&
               (path.size() == length || path[length] == L'\\');
    }

    bool RelativePath(const wchar_t *name, std::wstring &relative) const {
        if (!name || !*name || wcslen(name) >= MAX_PATH) {
            return false;
        }
        std::wstring input(name);
        wp::normalize_separators(input.data());
        if (_wcsnicmp(input.c_str(), L"\\\\?\\UNC\\", 8) == 0) {
            input = L"\\\\" + input.substr(8);
        } else if (input.starts_with(L"\\\\?\\")) {
            input.erase(0, 4);
        }
        if (input.starts_with(L"\\\\.\\") || input.find_first_of(L"*?\"<>|") != std::wstring::npos) {
            return false;
        }
        wchar_t full[MAX_PATH]{};
        const DWORD length = GetFullPathNameW(input.c_str(), MAX_PATH, full, nullptr);
        if (!length || length >= MAX_PATH) {
            return false;
        }
        const std::wstring prefix = _gameDirectory + L"\\";
        if (length <= prefix.size() || _wcsnicmp(full, prefix.c_str(), prefix.size()) != 0) {
            return false;
        }
        relative.assign(full + prefix.size(), length - prefix.size());
        while (!relative.empty() && relative.back() == L'\\') {
            relative.pop_back();
        }
        std::size_t start = 0;
        while (start < relative.size()) {
            const auto end = relative.find(L'\\', start);
            const auto part = std::wstring_view(relative).substr(start, end - start);
            if (part.empty() || part == L"." || part == L".." || part.back() == L'.' || part.back() == L' ' ||
                part.find(L':') != std::wstring_view::npos) {
                return false;
            }
            if (end == std::wstring::npos) {
                break;
            }
            start = end + 1;
        }
        return !relative.empty();
    }

private:
    Runtime() = default;

    std::wstring _gameDirectory;
    bool _layered = false;
    std::atomic<bool> _prepared{false};
    std::atomic<bool> _classificationReady{false};
    DocumentRepository _documents;
    std::vector<wrg::mods::Manifest> _mods;
    std::vector<std::wstring> _names;
    int _baselineIndex = -1;
    std::vector<int> _layers;
    MountResult _result;
};

}
