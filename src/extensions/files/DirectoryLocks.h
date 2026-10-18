#pragma once
#include "LockedPath.h"
#include <memory>

class DirectoryLocks {
public:
    DirectoryLocks() = default;
    void HoldAncestors(const LockedPath& path) {
        const auto finalPath = path.FinalPath();
        const auto volume = finalPath.find(L"}\\");
        if (!finalPath.starts_with(L"\\\\?\\Volume{") || volume == std::wstring::npos) {
            throw std::runtime_error("Verified extensions require a stable local volume path");
        }
        std::size_t separator = finalPath.find(L'\\', volume + 2);
        while (separator != std::wstring::npos) {
            _directories.push_back(std::make_unique<LockedPath>(finalPath.substr(0, separator), true));
            separator = finalPath.find(L'\\', separator + 1);
        }
    }

private:
    std::vector<std::unique_ptr<LockedPath>> _directories;
};
