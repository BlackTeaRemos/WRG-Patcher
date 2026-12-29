#pragma once
#include "LockedPath.h"
#include <memory>

class DirectoryLocks {
public:
    DirectoryLocks() = default;
    void HoldAncestors(const LockedPath& path) {
        const auto finalPath = path.FinalPath();
        constexpr std::size_t DEVICE_PREFIX_LENGTH = 4;
        const auto rootEnd = finalPath.find(L'\\', DEVICE_PREFIX_LENGTH);
        std::size_t separator = finalPath.find(L'\\', rootEnd + 1);
        while (separator != std::wstring::npos) {
            _directories.push_back(std::make_unique<LockedPath>(finalPath.substr(0, separator), true));
            separator = finalPath.find(L'\\', separator + 1);
        }
    }

private:
    std::vector<std::unique_ptr<LockedPath>> _directories;
};
