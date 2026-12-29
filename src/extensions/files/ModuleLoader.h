#pragma once
#include "LockedPath.h"
#include "../../internal.h"

namespace wrg::extensions {
class ModuleLoader final {
public:
    static void RequireUnredirected(const wchar_t* filename) {
        if (GetModuleHandleW(filename)) {
            throw std::runtime_error("An extension with this basename is already loaded");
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
            filename, &activation)) {
            throw std::runtime_error("Activation-context DLL redirection is incompatible with verified extensions");
        }
        const DWORD error = GetLastError();
        if (error != ERROR_SXS_KEY_NOT_FOUND && error != ERROR_SXS_SECTION_NOT_FOUND
            && error != ERROR_SXS_ACTIVATION_CONTEXT_DISABLED) {
            throw std::runtime_error("Cannot establish an unredirected extension load");
        }
    }

    static HMODULE Load(const LockedPath& image, const wchar_t* filename) {
        RequireUnredirected(filename);
        const auto path = image.LoaderPath();
        const LockedPath candidate(path, false);
        if (!candidate.SameFile(image)) {
            throw std::runtime_error("Extension load path differs from the locked image");
        }
        wrg_log(L"EXTENSION-LOAD", path.c_str(), L"restricted-system32-dependencies");
        const HMODULE module = LoadLibraryExW(path.c_str(), nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (!module) {
            const DWORD error = GetLastError();
            throw std::runtime_error("Windows refused the extension image (error " + std::to_string(error) + ")");
        }
        try {
            __RequireLoadedIdentity(module, image);
        } catch (...) {
            FreeLibrary(module);
            throw;
        }
        return module;
    }

private:
    ModuleLoader() = delete;

    static void __RequireLoadedIdentity(HMODULE module, const LockedPath& image) {
        std::wstring path(32768, L'\0');
        const DWORD length = GetModuleFileNameW(module, path.data(), static_cast<DWORD>(path.size()));
        if (!length || length >= path.size()) {
            throw std::runtime_error("Cannot identify the loaded extension module");
        }
        path.resize(length);
        const LockedPath loaded(path, false);
        if (!loaded.SameFile(image)) {
            throw std::runtime_error("Windows redirected the extension load");
        }
    }
};
}
