#pragma once
#include "../internal.h"
#include <string>
#pragma comment(lib, "user32.lib")

class StartupFailure {
public:
    [[noreturn]] static void Stop(const char* reason) {
        wchar_t message[1024]{};
        MultiByteToWideChar(CP_UTF8, 0, reason, -1, message, 1024);
        wrg_log(L"EXTENSION-REFUSED", message, L"startup stopped before mod content loading");
        MessageBoxW(nullptr, message, L"Wargame extension validation failed", MB_OK | MB_ICONERROR);
        TerminateProcess(GetCurrentProcess(), ERROR_INVALID_DLL);
        ExitProcess(ERROR_INVALID_DLL);
    }

private:
    StartupFailure() = delete;
};
