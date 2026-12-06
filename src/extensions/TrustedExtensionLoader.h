#pragma once
#include "../internal.h"
#include "../IsModFolderName.h"
#include "model/VerifiedExtension.h"
#include "model/ExtensionRequirements.h"
#include "model/LoadedExtensionRelease.h"
#include "files/DirectoryLocks.h"
#include "../ndf/hooks/NativeHookBroker.h"
#include <memory>

class TrustedExtensionLoader {
public:
    static void PrepareEnabled() {
        __Instance().__Prepare();
    }
    static void LoadPrepared() {
        __Instance().__Load();
    }
    static bool Required() {
        return !__Instance()._candidates.empty();
    }

private:
    TrustedExtensionLoader() = default;
    bool _attempted = false;
    bool _loadAttempted = false;
    HMODULE _module = nullptr;
    std::string _gameHash;
    DirectoryLocks _ancestors;
    std::unique_ptr<LockedPath> _modsRoot;
    std::vector<std::unique_ptr<LockedPath>> _directories;
    std::vector<std::unique_ptr<VerifiedExtension>> _candidates;

    static TrustedExtensionLoader& __Instance() {
        static auto* runtime = new TrustedExtensionLoader();
        return *runtime;
    }
    void __Prepare() {
        if (_attempted) {
            throw std::runtime_error("Extension startup was requested more than once");
        }
        _attempted = true;
        _modsRoot = std::make_unique<LockedPath>(g_modsroot, true);
        _ancestors.HoldAncestors(*_modsRoot);
        bool required = false;
        std::vector<std::size_t> providers;
        for (int modIndex = 0; modIndex < g_nmods; ++modIndex) {
            if (!IsModFolderName(g_mods[modIndex])) {
                throw std::runtime_error("Invalid enabled mod directory");
            }
            const auto selectedDirectory = _modsRoot->FinalPath() + L"\\" + g_mods[modIndex];
            if (!LockedPath::Exists(selectedDirectory)) {
                continue;
            }
            auto directory = std::make_unique<LockedPath>(selectedDirectory, true);
            directory->RequireInside(*_modsRoot);
            const auto path = directory->FinalPath();
            if (ExtensionRequirements::Read(*directory)) {
                wrg_log(L"EXTENSION-REQUIRED", path.c_str(), nullptr);
                required = true;
            }
            const bool image = LockedPath::Exists(path + L"\\" + ExtensionContract::DLL_FILE);
            if (image) {
                providers.push_back(_directories.size());
            }
            _directories.push_back(std::move(directory));
        }
        if (providers.empty()) {
            if (required) {
                throw std::runtime_error("Enabled mod requires blacktearemos_extensions.dll, but no approved package is enabled");
            }
            if (!wrg_layered_active()) {
                return;
            }
        }
        if (!providers.empty()) {
            __RequireUnredirectedLoad();
        }
        std::wstring executable(32768, L'\0');
        const DWORD length = GetModuleFileNameW(nullptr, executable.data(), static_cast<DWORD>(executable.size()));
        if (!length || length >= executable.size()) {
            throw std::runtime_error("Cannot locate the game executable");
        }
        executable.resize(length);
        LockedPath game(executable, false);
        const auto gameBytes = game.Read(512 * 1024 * 1024);
        const auto gameHash = Sha256::Hex(Sha256::Digest(gameBytes));
        _gameHash = gameHash;
        if (wrg_layered_active() && wrg::ndf::NativeHookBroker::ValidateCore(gameHash) != WRG_OK) {
            throw std::runtime_error("The game revision does not support native layered NDF loading");
        }
        for (std::size_t provider : providers) {
            const auto providerPath = _directories[provider]->FinalPath();
            wrg_log(L"EXTENSION-CHECK", providerPath.c_str(), nullptr);
            auto candidate = std::make_unique<VerifiedExtension>(*_directories[provider], gameHash);
            if (!_candidates.empty() && (candidate->Description().imageHash != _candidates.front()->Description().imageHash
                || candidate->Description().version != _candidates.front()->Description().version)) {
                throw std::runtime_error("Enabled mods provide conflicting approved extension builds");
            }
            wrg::ndf::Runtime::Instance().ObserveExtension(providerPath, candidate->Description().imageHash);
            _candidates.push_back(std::move(candidate));
        }
    }
    void __Load() {
        if (!_attempted || _loadAttempted) {
            throw std::runtime_error("Extension load has no unused verified preparation");
        }
        _loadAttempted = true;
        if (_candidates.empty()) {
            __EnsureLayeredCore();
            return;
        }
        __RequireUnredirectedLoad();
        const auto& approved = *_candidates.front();
        const auto path = approved.Image().LoaderPath();
        LockedPath loadCandidate(path, false);
        if (!loadCandidate.SameFile(approved.Image())) {
            throw std::runtime_error("Extension load path differs from the verified image");
        }
        wrg_log(L"EXTENSION-LOAD", path.c_str(), L"restricted-system32-dependencies");
        _module = LoadLibraryExW(path.c_str(), nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (!_module) {
            const DWORD loadError = GetLastError();
            throw std::runtime_error("Windows refused the verified extension image: " + std::to_string(loadError));
        }
        __RequireLoadedIdentity(approved.Image());
        if (wrg_layered_active()) {
            wrg_rehook_known();
        }
        const auto release = LoadedExtensionRelease::Read(_module, approved.Description().version);
        const std::string changeIdentifiers(release.changes);
        const std::wstring changes(changeIdentifiers.begin(), changeIdentifiers.end());
        wrg_log(L"EXTENSION-DECLARED-CHANGES", path.c_str(), changes.c_str());
        auto initialize = reinterpret_cast<WrgPluginInitFn>(GetProcAddress(_module, "WrgPluginInit"));
        if (!initialize) {
            throw std::runtime_error("Loaded extension has no initialization export");
        }
        WrgPlugin description{};
        wrg::ndf::NativeHookBroker::RegistrationScope ndfRegistration(_module, _gameHash);
        if (initialize(wrg_api(), &description) != WRG_OK
            || description.api_version != ((WRG_API_VERSION_MAJOR << 16) | WRG_API_VERSION_MINOR)
            || !description.version || approved.Description().version != description.version) {
            throw std::runtime_error("Approved extension initialization failed; the modded startup cannot continue");
        }
        __EnsureLayeredCore();
        const auto& metadata = approved.Description();
        const std::wstring identity = L"version=" + std::wstring(metadata.version.begin(), metadata.version.end())
            + L" sha256=" + std::wstring(metadata.imageHash.begin(), metadata.imageHash.end());
        wrg_log(L"EXTENSION-VERIFIED", path.c_str(), identity.c_str());
        wrg_log(L"EXTENSION-READY-CHANGES", path.c_str(), changes.c_str());
    }
    void __EnsureLayeredCore() const {
        if (!wrg_layered_active()) {
            return;
        }
        if (wrg::ndf::NativeHookBroker::CompleteCore(_gameHash) != WRG_OK) {
            throw std::runtime_error("Native layered NDF hook ownership could not be verified");
        }
        if (wrg::ndf::NativeHookBroker::LegacyActive()) {
            wrg_log(L"NDF-NATIVE-HOOKS", L"approved legacy extension", L"verified direct hooks; composed archive input");
        }
    }
    void __RequireLoadedIdentity(const LockedPath& approved) const {
        std::wstring path(32768, L'\0');
        const DWORD length = GetModuleFileNameW(_module, path.data(), static_cast<DWORD>(path.size()));
        if (!length || length >= path.size()) {
            throw std::runtime_error("Cannot identify the loaded extension module");
        }
        path.resize(length);
        LockedPath loaded(path, false);
        if (!loaded.SameFile(approved)) {
            throw std::runtime_error("Windows redirected the approved extension load");
        }
    }
    static void __RequireUnredirectedLoad() {
        if (GetModuleHandleW(ExtensionContract::DLL_FILE)) {
            throw std::runtime_error("An extension with the approved basename is already loaded outside this loader");
        }
        std::wstring executable(32768, L'\0');
        const DWORD length = GetModuleFileNameW(nullptr, executable.data(), static_cast<DWORD>(executable.size()));
        if (!length || length >= executable.size()) {
            throw std::runtime_error("Cannot check DLL redirection policy");
        }
        executable.resize(length);
        if (LockedPath::Exists(executable + L".local")) {
            throw std::runtime_error("Local DLL redirection is incompatible with verified extensions");
        }
        ACTCTX_SECTION_KEYED_DATA activation{};
        activation.cbSize = sizeof(activation);
        if (FindActCtxSectionStringW(0, nullptr, ACTIVATION_CONTEXT_SECTION_DLL_REDIRECTION,
            ExtensionContract::DLL_FILE, &activation)) {
            throw std::runtime_error("Activation-context DLL redirection is incompatible with verified extensions");
        }
        const DWORD error = GetLastError();
        if (error != ERROR_SXS_KEY_NOT_FOUND && error != ERROR_SXS_SECTION_NOT_FOUND
            && error != ERROR_SXS_ACTIVATION_CONTEXT_DISABLED) {
            throw std::runtime_error("Cannot establish an unredirected extension load");
        }
    }
};
