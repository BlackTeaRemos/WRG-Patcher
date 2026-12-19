#pragma once

#include "VirtualFileAsync.h"
#include <cstddef>
#include <iterator>

namespace wrg::ndf {

class VirtualFileCompletionHooks final {
    struct IoStatus {
        union { LONG status; void* pointer; };
        ULONG_PTR information;
    };
    struct NativeEntry {
        void* key;
        void* context;
        IoStatus result;
    };

    static_assert(sizeof(IoStatus) == 8 && sizeof(NativeEntry) == sizeof(OVERLAPPED_ENTRY));
    static_assert(offsetof(NativeEntry, context) == offsetof(OVERLAPPED_ENTRY, lpOverlapped));
    static_assert(offsetof(NativeEntry, result) == offsetof(OVERLAPPED_ENTRY, Internal));
    static_assert(offsetof(NativeEntry, result) + offsetof(IoStatus, information)
        == offsetof(OVERLAPPED_ENTRY, dwNumberOfBytesTransferred));

    using Remove = LONG (NTAPI*)(HANDLE, void**, void**, IoStatus*, LARGE_INTEGER*);
    using RemoveEx = LONG (NTAPI*)(HANDLE, NativeEntry*, ULONG, ULONG*, LARGE_INTEGER*, BOOLEAN);
    inline static Remove _remove = nullptr;
    inline static RemoveEx _removeEx = nullptr;

    static BOOL WINAPI Dequeue(HANDLE port, DWORD* received, ULONG_PTR* key,
                               OVERLAPPED** context, DWORD timeout) {
        const BOOL result = GetQueuedCompletionStatus(port, received, key, context, timeout);
        const DWORD error = GetLastError();
        if (key && context && (result || *context)) {
            VirtualFileAsync::Complete(*key, *context);
        }
        SetLastError(error);
        return result;
    }

    static BOOL WINAPI DequeueEx(HANDLE port, OVERLAPPED_ENTRY* entries, ULONG count,
                                 ULONG* removed, DWORD timeout, BOOL alertable) {
        const BOOL result = GetQueuedCompletionStatusEx(port, entries, count, removed, timeout, alertable);
        const DWORD error = GetLastError();
        if (result) {
            for (ULONG index = 0; index < *removed; ++index) {
                VirtualFileAsync::Complete(entries[index].lpCompletionKey, entries[index].lpOverlapped);
            }
        }
        SetLastError(error);
        return result;
    }

    static LONG NTAPI NativeDequeue(HANDLE port, void** key, void** context,
                                    IoStatus* result, LARGE_INTEGER* timeout) {
        const LONG status = _remove(port, key, context, result, timeout);
        if (status == 0) {
            VirtualFileAsync::Complete(*key, *context);
        }
        return status;
    }

    static LONG NTAPI NativeDequeueEx(HANDLE port, NativeEntry* entries, ULONG count,
                                      ULONG* removed, LARGE_INTEGER* timeout, BOOLEAN alertable) {
        const LONG status = _removeEx(port, entries, count, removed, timeout, alertable);
        if (status == 0) {
            for (ULONG index = 0; index < *removed; ++index) {
                VirtualFileAsync::Complete(entries[index].key, entries[index].context);
            }
        }
        return status;
    }

public:
    static bool Owns(const char* name) noexcept {
        static constexpr const char* NAMES[] = {
            "GetQueuedCompletionStatus", "GetQueuedCompletionStatusEx",
            "NtRemoveIoCompletion", "NtRemoveIoCompletionEx",
            "ZwRemoveIoCompletion", "ZwRemoveIoCompletionEx"
        };
        return std::any_of(std::begin(NAMES), std::end(NAMES), [&](const char* candidate) {
            return std::strcmp(name, candidate) == 0;
        });
    }

    static void Install() {
        const auto ntdll = GetModuleHandleW(L"ntdll.dll");
        _remove = reinterpret_cast<Remove>(GetProcAddress(ntdll, "NtRemoveIoCompletion"));
        _removeEx = reinterpret_cast<RemoveEx>(GetProcAddress(ntdll, "NtRemoveIoCompletionEx"));
        if (!_remove || !_removeEx) {
            throw std::runtime_error("Native completion dequeue services are unavailable");
        }
        const auto hook = [](const char* name, auto function) {
            wrg_hook_all(name, reinterpret_cast<void*>(function));
        };
        hook("GetQueuedCompletionStatus", &Dequeue);
        hook("GetQueuedCompletionStatusEx", &DequeueEx);
        hook("NtRemoveIoCompletion", &NativeDequeue);
        hook("NtRemoveIoCompletionEx", &NativeDequeueEx);
        hook("ZwRemoveIoCompletion", &NativeDequeue);
        hook("ZwRemoveIoCompletionEx", &NativeDequeueEx);
    }
};

}
