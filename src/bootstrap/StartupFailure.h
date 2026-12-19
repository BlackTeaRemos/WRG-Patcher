#pragma once
#include "../internal.h"
#include <string>
#pragma comment(lib, "user32.lib")

class StartupFailure {
public:
    static bool IsStopping() noexcept {
        return InterlockedCompareExchange(&_stopping, 0, 0) != 0;
    }

    [[noreturn]] static void Stop(const char* reason) {
        if (InterlockedCompareExchange(&_stopping, 1, 0) == 0) {
            wchar_t message[1024]{};
            MultiByteToWideChar(CP_UTF8, 0, reason, -1, message, 1024);
            wrg_log(L"STARTUP-REFUSED", message, L"startup stopped before mod content loading");
            MessageBoxW(nullptr, message, L"Wargame mod startup failed", MB_OK | MB_ICONERROR);
        }
        TerminateProcess(GetCurrentProcess(), ERROR_INVALID_DLL);
        ExitProcess(ERROR_INVALID_DLL);
    }

private:
    inline static volatile LONG _stopping = 0;
    StartupFailure() = delete;
};
