#pragma once

#include "../../internal.h"
#include <cstdio>
#include <cstdint>
#include <string_view>

namespace wrg::ndf {

class HeapIntegrity final {
    enum class Mode { Disabled, Full, Voice, Observe };

public:
    enum class Boundary { Extension, Document, Descriptor, VoiceInit, VoiceGrowth };

    static bool Prepare() noexcept {
        if (_configured) { return _ready; }
        _configured = true;
        Mode mode = Mode::Disabled;
        if (!SelectMode(mode)) { return false; }
        if (mode == Mode::Disabled) {
            _ready = true;
            return true;
        }
        wchar_t path[MAX_PATH]{};
        if (_snwprintf_s(path, _countof(path), _TRUNCATE, L"%ls\\ndf-heap-%lu-%llu.log",
                g_modsroot, GetCurrentProcessId(),
                static_cast<unsigned long long>(GetTickCount64())) < 0) {
            return false;
        }
        _trace = CreateFileW(path, GENERIC_WRITE, FILE_SHARE_READ, nullptr,
            CREATE_NEW, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
        if (_trace == INVALID_HANDLE_VALUE) { return false; }
        _mode = mode;
        _ready = true;
        const char* name = mode == Mode::Voice ? "voice" : mode == Mode::Observe ? "observe" : "full";
        Trace("MODE", name, 0, 0, nullptr);
        wrg_log(L"NDF-HEAP-DIAGNOSTICS", path, nullptr);
        return true;
    }

    static bool Enabled() noexcept { return _mode != Mode::Disabled; }

    class DocumentScope {
    public:
        DocumentScope(std::uintptr_t destination, std::uintptr_t stream, int source) noexcept
            : _oldDestination(_destination), _oldStream(_stream), _oldSource(_source) {
            _destination = destination;
            _stream = stream;
            _source = source;
        }
        ~DocumentScope() {
            _destination = _oldDestination;
            _stream = _oldStream;
            _source = _oldSource;
        }
        DocumentScope(const DocumentScope&) = delete;
        DocumentScope& operator=(const DocumentScope&) = delete;
    private:
        std::uintptr_t _oldDestination;
        std::uintptr_t _oldStream;
        int _oldSource;
    };

    static void Check(Boundary boundary, const char* stage, std::uintptr_t object = 0,
                      std::uintptr_t detail = 0) noexcept {
        if (_mode == Mode::Disabled) { return; }
        if (_mode == Mode::Voice && boundary != Boundary::VoiceInit && boundary != Boundary::VoiceGrowth) {
            return;
        }
        if (_mode == Mode::Observe && boundary != Boundary::Document && boundary != Boundary::VoiceInit) {
            return;
        }
        const DWORD error = GetLastError();
        if (_mode == Mode::Observe) {
            Trace("OBSERVE", stage, object, detail, nullptr);
        } else {
            Validate(stage, object, detail);
        }
        SetLastError(error);
    }

private:
    static void Validate(const char* stage, std::uintptr_t object, std::uintptr_t detail) noexcept {
        Trace("CHECK", stage, object, detail, nullptr);
        HANDLE heaps[256]{};
        const DWORD count = GetProcessHeaps(_countof(heaps), heaps);
        if (!count || count > _countof(heaps)) {
            Fail("enumeration", stage, object, detail, nullptr);
        }
        for (DWORD index = 0; index < count; ++index) {
            if (!HeapValidate(heaps[index], 0, nullptr)) {
                Fail("CORRUPT", stage, object, detail, heaps[index]);
            }
        }
        Trace("PASS", stage, object, detail, nullptr);
    }

    static bool SelectMode(Mode& mode) noexcept {
        wchar_t value[8]{};
        const DWORD count = GetEnvironmentVariableW(L"WRG_NDF_HEAP_SCOPE", value, _countof(value));
        if (count && count < _countof(value)) {
            const std::wstring_view scope(value, count);
            if (scope == L"voice") { mode = Mode::Voice; return true; }
            if (scope == L"observe") { mode = Mode::Observe; return true; }
        }
        wchar_t marker[MAX_PATH]{};
        if (_snwprintf_s(marker, _countof(marker), _TRUNCATE,
                L"%ls\\ndf-heap-diagnostics.txt", g_modsroot) < 0) {
            return false;
        }
        const DWORD attributes = GetFileAttributesW(marker);
        if (attributes == INVALID_FILE_ATTRIBUTES) {
            const DWORD error = GetLastError();
            return error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND;
        }
        if (attributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) {
            return false;
        }
        mode = Mode::Full;
        return true;
    }

    static void Trace(const char* result, const char* stage, std::uintptr_t object,
                      std::uintptr_t detail, HANDLE heap) noexcept {
        char line[384]{};
        const int length = _snprintf_s(line, _countof(line), _TRUNCATE,
            "%llu tid=%lu %s %s document=%08lX stream=%08lX source=%08lX object=%08lX detail=%08lX heap=%p\r\n",
            static_cast<unsigned long long>(GetTickCount64()), GetCurrentThreadId(), result, stage,
            static_cast<unsigned long>(_destination), static_cast<unsigned long>(_stream),
            static_cast<unsigned long>(_source), static_cast<unsigned long>(object),
            static_cast<unsigned long>(detail), heap);
        DWORD written = 0;
        if (length > 0) {
            WriteFile(_trace, line, static_cast<DWORD>(length), &written, nullptr);
        }
    }

    [[noreturn]] static void Fail(const char* reason, const char* stage, std::uintptr_t object,
                                  std::uintptr_t detail, HANDLE heap) noexcept {
        Trace(reason, stage, object, detail, heap);
        FlushFileBuffers(_trace);
        TerminateProcess(GetCurrentProcess(), 0xc0000374u);
        ExitProcess(0xc0000374u);
    }

    inline static bool _configured = false;
    inline static bool _ready = false;
    inline static Mode _mode = Mode::Disabled;
    inline static HANDLE _trace = INVALID_HANDLE_VALUE;
    inline static thread_local std::uintptr_t _destination = 0;
    inline static thread_local std::uintptr_t _stream = 0;
    inline static thread_local int _source = 0;
};

}
