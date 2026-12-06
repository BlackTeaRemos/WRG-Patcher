#pragma once

#include "../../internal.h"
#include <psapi.h>
#include <cstdint>
#include <cwchar>
#include <mutex>

#pragma comment(lib, "psapi.lib")

namespace wrg::ndf {

class PreparationMetrics final {
public:
    class Scope final {
    public:
        explicit Scope(const wchar_t* stage, std::uint64_t bytes = 0) noexcept
            : _stage(stage), _bytes(bytes), _thread(GetCurrentThreadId()) {
            _enabled = Enabled();
            if (!_enabled) { return; }
            const auto error = GetLastError();
            QueryPerformanceFrequency(&_frequency);
            _before.cb = sizeof(_before);
            GetProcessMemoryInfo(GetCurrentProcess(),
                reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&_before), sizeof(_before));
            QueryPerformanceCounter(&_started);
            SetLastError(error);
        }

        Scope(const Scope&) = delete;
        Scope& operator=(const Scope&) = delete;

        ~Scope() noexcept {
            if (!_enabled) { return; }
            const auto error = GetLastError();
            LARGE_INTEGER ended{};
            QueryPerformanceCounter(&ended);
            PROCESS_MEMORY_COUNTERS_EX after{};
            after.cb = sizeof(after);
            GetProcessMemoryInfo(GetCurrentProcess(),
                reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&after), sizeof(after));
            const auto elapsed = _frequency.QuadPart > 0
                ? (ended.QuadPart - _started.QuadPart) * 1000000 / _frequency.QuadPart : 0;
            wchar_t detail[384]{};
            swprintf_s(detail,
                L"elapsed_us=%lld bytes=%llu thread=%lu process_private_before=%llu "
                L"process_private_after=%llu process_working_set=%llu process_peak_working_set=%llu",
                elapsed, static_cast<unsigned long long>(_bytes), _thread,
                static_cast<unsigned long long>(_before.PrivateUsage),
                static_cast<unsigned long long>(after.PrivateUsage),
                static_cast<unsigned long long>(after.WorkingSetSize),
                static_cast<unsigned long long>(after.PeakWorkingSetSize));
            Log(L"NDF-PERF", _stage, detail);
            SetLastError(error);
        }

    private:
        const wchar_t* _stage;
        std::uint64_t _bytes;
        DWORD _thread;
        bool _enabled = false;
        LARGE_INTEGER _frequency{};
        LARGE_INTEGER _started{};
        PROCESS_MEMORY_COUNTERS_EX _before{};
    };

    static bool Enabled() noexcept {
        static const bool enabled = [] {
            const auto error = GetLastError();
            wchar_t value[2]{};
            const auto count = GetEnvironmentVariableW(L"WRG_NDF_PROFILE", value, 2);
            SetLastError(error);
            return count == 1 && value[0] == L'1';
        }();
        return enabled;
    }

    static void Log(const wchar_t* tag, const wchar_t* subject, const wchar_t* detail) noexcept {
        const auto error = GetLastError();
        try {
            const std::lock_guard lock(LogMutex());
            wrg_log(tag, subject, detail);
        } catch (...) {
        }
        SetLastError(error);
    }

private:
    static std::mutex& LogMutex() {
        static std::mutex mutex;
        return mutex;
    }
};

}
