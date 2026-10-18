#pragma once
#include <windows.h>
#include "../../../include/wrg_patcher.h"
#include "../../../include/wrg_extension_release.h"
#include <cstring>
#include <stdexcept>
#include <string>

/** Require the approved image to describe its compiled identity before installing hooks. */
class LoadedExtensionRelease {
public:
    static WrgExtensionRelease Read(HMODULE module, const std::string& approvedVersion) {
        const auto describe = reinterpret_cast<WrgExtensionDescribeFn>(
            GetProcAddress(module, "WrgExtensionDescribe"));
        WrgExtensionRelease description{};
        if (!describe || describe(sizeof(description), &description) != WRG_OK
            || description.contractVersion != 1 || description.gameRevision != 131545
            || !std::memchr(description.version, '\0', sizeof(description.version))
            || !std::memchr(description.changes, '\0', sizeof(description.changes))
            || approvedVersion != description.version || description.changes[0] == '\0') {
            throw std::runtime_error("Approved extension release description is missing or inconsistent");
        }
        for (const char* character = description.changes; *character != '\0'; ++character) {
            if (*character < 0x20 || *character > 0x7E) {
                throw std::runtime_error("Extension change identifiers must be printable ASCII");
            }
        }
        return description;
    }

private:
    LoadedExtensionRelease() = delete;
};
