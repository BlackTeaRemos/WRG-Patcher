#pragma once

#include "../internal.h"
#include <format>
#include <string>

class PackOpenDiagnostics final {
public:
    static HANDLE Report(const wchar_t *requestedPath, const wchar_t *openedPath,
                         const wchar_t *route, HANDLE handle, DWORD openError) {
        bool succeeded = handle != INVALID_HANDLE_VALUE;
        std::wstring detail = std::format(L"{} route={} error={}", openedPath, route,
                                         succeeded ? ERROR_SUCCESS : openError);
        wrg_log(succeeded ? route : L"PACK-OPEN-FAILED", requestedPath, detail.c_str());
        SetLastError(openError);
        return handle;
    }
};
