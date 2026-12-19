#pragma once
#if defined(WRG_RELEASE) || !defined(WRG_DEVELOPMENT_PROVIDERS)
#error Development providers are excluded from release builds
#endif

#include "../extensions/model/VerifiedExtension.h"
#include "wrg_provider.h"
#include <bit>
#include <memory>

class DevelopmentProvider final {
public:
    static void Load(HMODULE runtime) {
        if (!runtime) {
            return;
        }
        wchar_t digest[65]{};
        const DWORD length = GetEnvironmentVariableW(L"WRG_DEV_PROVIDER_SHA256", digest, 65);
        if (!length) {
            return;
        }
        if (length != 64 || GetModuleHandleW(L"wgrd_provider.dll")) {
            throw std::runtime_error("Invalid development provider selection");
        }
        const auto query = std::bit_cast<WgrdRuntimeQueryV1>(GetProcAddress(runtime, "WgrdRuntimeGetApiV1"));
        const WgrdRuntimeApiV1* api = nullptr;
        if (!query || query(WGRD_RUNTIME_ABI_V1, &api) != 0 || !api) {
            throw std::runtime_error("Missing development runtime directory");
        }
        auto image = __Open(digest);
        const auto path = image->LoaderPath();
        LockedPath candidate(path, false);
        if (!candidate.SameFile(*image)) {
            throw std::runtime_error("Development image path changed");
        }
        const HMODULE module = LoadLibraryExW(path.c_str(), nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (!module) {
            throw std::runtime_error("Cannot load the selected development provider");
        }
        std::wstring resolved(32768, L'\0');
        const DWORD size = GetModuleFileNameW(module, resolved.data(), static_cast<DWORD>(resolved.size()));
        if (!size || size >= resolved.size()) {
            throw std::runtime_error("Cannot resolve the development provider");
        }
        resolved.resize(size);
        LockedPath loaded(resolved, false);
        const auto entry = GetProcAddress(module, WGRD_PROVIDER_ENTRY_V1);
        HMODULE owner = nullptr;
        constexpr DWORD FLAGS = GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN;
        if (!image->SameFile(loaded) || !entry
            || !GetModuleHandleExW(FLAGS, reinterpret_cast<LPCWSTR>(entry), &owner) || owner != module) {
            throw std::runtime_error("Unexpected development module or initializer");
        }
        const auto initialize = std::bit_cast<WgrdProviderEntryV1>(entry);
        if (initialize(api) != 0) {
            throw std::runtime_error("Development provider registration failed");
        }
        wrg_log(L"DEVELOPMENT-PROVIDER", path.c_str(), digest);
    }

private:
    DevelopmentProvider() = delete;

    static std::unique_ptr<LockedPath> __Open(const wchar_t* expected) {
        const std::wstring path = std::wstring(g_gamedir) + L"\\wgrd_provider.dll";
        LockedPath directory(g_gamedir, true);
        auto image = std::make_unique<LockedPath>(path, false);
        image->RequireInside(directory);
        const auto bytes = image->Read(ExtensionContract::MAX_IMAGE_BYTES);
        const auto hash = Sha256::Hex(Sha256::Digest(bytes));
        const std::wstring actual(hash.begin(), hash.end());
        if (_wcsicmp(actual.c_str(), expected) != 0) {
            throw std::runtime_error("Development provider digest mismatch");
        }
        ApprovedImports::Require(PeImage(bytes));
        return image;
    }
};
