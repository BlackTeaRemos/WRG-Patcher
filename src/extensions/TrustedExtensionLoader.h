#pragma once
#include "../internal.h"
#include "../IsModFolderName.h"
#include "model/VerifiedExtension.h"
#include "model/ExtensionRequirements.h"
#include "model/LoadedExtensionRelease.h"
#include "files/DirectoryLocks.h"
#include "ModDllLoader.h"
#include "../ndf/hooks/NativeHookBroker.h"
#include <memory>
#if defined(WRG_DEVELOPMENT_PROVIDERS) && !defined(WRG_RELEASE)
#include "../development/DevelopmentProvider.h"
#endif

class TrustedExtensionLoader {
public:
    static void PrepareEnabled() {
        __Instance().__Prepare();
    }
    static void LoadPrepared() {
        auto& runtime = __Instance();
        runtime.__Load();
        runtime._modDlls.Load(runtime._directories);
#if defined(WRG_DEVELOPMENT_PROVIDERS) && !defined(WRG_RELEASE)
        DevelopmentProvider::Load(runtime._module);
#endif
    }
    static bool Required() {
        return !__Instance()._candidates.empty();
    }

private:
    TrustedExtensionLoader() = default;
    bool _attempted = false;
    bool _loadAttempted = false;
    HMODULE _module = nullptr;
    const wrg::ndf::NativeBuildContract* _nativeBuild = nullptr;
    wrg::extensions::ModDllLoader _modDlls;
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
            wrg::extensions::ModuleLoader::RequireUnredirected(ExtensionContract::DLL_FILE);
        }
        _nativeBuild = wrg::ndf::NativeBuildContract::Find(GetModuleHandleW(nullptr));
        if (wrg_layered_active()
            && (!_nativeBuild || wrg::ndf::NativeHookBroker::ValidateCore(*_nativeBuild) != WRG_OK)) {
            throw std::runtime_error("Native layered NDF hook compatibility could not be verified");
        }
        for (std::size_t provider : providers) {
            const auto providerPath = _directories[provider]->FinalPath();
            wrg_log(L"EXTENSION-CHECK", providerPath.c_str(), nullptr);
            auto candidate = std::make_unique<VerifiedExtension>(*_directories[provider]);
            if (!_candidates.empty() && (candidate->Description().imageHash != _candidates.front()->Description().imageHash
                || candidate->Description().version != _candidates.front()->Description().version)) {
                throw std::runtime_error("Enabled mods provide conflicting approved extension builds");
            }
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
        const auto& approved = *_candidates.front();
        const auto path = approved.Image().LoaderPath();
        _module = wrg::extensions::ModuleLoader::Load(approved.Image(), ExtensionContract::DLL_FILE);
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
        wrg::ndf::NativeHookBroker::RegistrationScope ndfRegistration(_module, _nativeBuild);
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
        if (!_nativeBuild || wrg::ndf::NativeHookBroker::CompleteCore(*_nativeBuild) != WRG_OK) {
            throw std::runtime_error("Native layered NDF hook ownership could not be verified");
        }
        if (wrg::ndf::NativeHookBroker::LegacyActive()) {
            wrg_log(L"NDF-NATIVE-HOOKS", L"approved legacy extension", L"verified direct hooks; composed archive input");
        }
    }
};
