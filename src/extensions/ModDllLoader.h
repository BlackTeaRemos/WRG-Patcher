#pragma once
#include "ExtensionContract.h"
#include "files/ModuleLoader.h"
#include <algorithm>
#include <filesystem>
#include <memory>
#if defined(WRG_RELEASE)
#include "model/SignedModDll.h"
#endif

namespace wrg::extensions {
class ModDllLoader final {
public:
    ModDllLoader() = default;

    void Load(const std::vector<std::unique_ptr<LockedPath>>& enabled) {
        for (const auto& directory : enabled) {
            std::wstring root;
            try {
                root = directory->LoaderPath();
                __LoadDirectory(*directory, root);
            } catch (const std::exception& error) {
                __Rejected(root, error);
            }
        }
    }

private:
    std::vector<LockedPath> _images;

    void __LoadDirectory(const LockedPath& directory, const std::wstring& root) {
        std::vector<std::wstring> names;
        for (const auto& entry : std::filesystem::directory_iterator(root)) {
            const auto& path = entry.path();
            if (_wcsicmp(path.extension().c_str(), L".dll") != 0) {
                continue;
            }
            const auto name = path.filename().wstring();
            if (_wcsicmp(name.c_str(), ExtensionContract::DLL_FILE) != 0) {
                names.push_back(name);
            }
        }
        std::sort(names.begin(), names.end());
        for (const auto& name : names) {
            const auto path = root + L"\\" + name;
            try {
                LockedPath image(path, false);
                image.RequireInside(directory);
#if defined(WRG_RELEASE)
                SignedModDll::Verify(image, name);
#endif
                ModuleLoader::Load(image, name.c_str());
                _images.push_back(std::move(image));
                wrg_log(L"MOD-DLL-LOADED", path.c_str(), nullptr);
            } catch (const std::exception& error) {
                __Rejected(path, error);
            }
        }
    }

    static void __Rejected(const std::wstring& path, const std::exception& error) {
        const std::string reason(error.what());
        const std::wstring detail(reason.begin(), reason.end());
        wrg_log(L"MOD-DLL-REJECTED", path.c_str(), detail.c_str());
    }
};
}
