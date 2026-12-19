#pragma once

#include "VirtualFileAsync.h"
#include "VirtualFileCompletionHooks.h"
#include <cstddef>
#include <climits>
#include <iterator>

namespace wrg::ndf {

class VirtualFileHooks final {
    using Handles = VirtualFileHandles;
    using File = Handles::OpenFile;

    struct IoStatus {
        union { LONG status; void* pointer; };
        ULONG_PTR information;
    };

    static constexpr LONG NT_SUCCESS = 0;
    static constexpr LONG NT_EOF = static_cast<LONG>(0xc0000011u);
    static constexpr LONG NT_INVALID = static_cast<LONG>(0xc000000du);
    static constexpr LONG NT_UNSUPPORTED = static_cast<LONG>(0xc00000bbu);
    static constexpr LONG NT_ACCESS = static_cast<LONG>(0xc0000022u);
    static constexpr LONG NT_IO_ERROR = static_cast<LONG>(0xc0000185u);
    static constexpr LONG NT_LENGTH = static_cast<LONG>(0xc0000004u);

    using NtRead = LONG (NTAPI*)(HANDLE,HANDLE,void*,void*,IoStatus*,void*,ULONG,LARGE_INTEGER*,ULONG*);
    using NtQuery = LONG (NTAPI*)(HANDLE,IoStatus*,void*,ULONG,ULONG);
    using NtSet = NtQuery;
    using NtClose = LONG (NTAPI*)(HANDLE);
    inline static NtRead _ntRead = nullptr;
    inline static NtQuery _ntQuery = nullptr;
    inline static NtSet _ntSet = nullptr;
    inline static NtClose _ntClose = nullptr;

    static BOOL Result(DWORD error) noexcept {
        if (error != ERROR_SUCCESS) {
            SetLastError(error);
            return FALSE;
        }
        return TRUE;
    }

    static LONG Status(IoStatus* iosb, LONG status, ULONG_PTR bytes = 0) noexcept {
        if (iosb) {
            iosb->status = status;
            iosb->information = bytes;
        }
        return status;
    }

    static void Signal(HANDLE event) noexcept {
        if (event) {
            SetEvent(reinterpret_cast<HANDLE>(reinterpret_cast<uintptr_t>(event) & ~uintptr_t{1}));
        }
    }

    static BOOL WINAPI Read(HANDLE handle, void* buffer, DWORD count, DWORD* received, OVERLAPPED* overlapped) {
        auto file = Handles::Find(handle);
        if (!file) {
            return ReadFile(handle, buffer, count, received, overlapped);
        }
        if (received) { *received = 0; }
        if ((!received && !overlapped) || (file->overlapped && !overlapped)) {
            return Result(ERROR_INVALID_PARAMETER);
        }
        std::optional<std::uint64_t> offset;
        if (overlapped) {
            offset = (static_cast<std::uint64_t>(overlapped->OffsetHigh) << 32) | overlapped->Offset;
            if (*offset > INT64_MAX) {
                return Result(ERROR_INVALID_PARAMETER);
            }
        }
        if (file->overlapped) {
            const HANDLE event = overlapped->hEvent;
            const bool suppressPort = (reinterpret_cast<uintptr_t>(event) & 1u) != 0;
            const auto status = VirtualFileAsync::Submit(file, VirtualFileAsync::Of(overlapped),
                buffer, count, *offset, event, overlapped, suppressPort);
            return Result(VirtualFileAsync::DosError(status));
        }

        DWORD got = 0;
        const auto error = Handles::Read(*file, buffer, count, offset, true, got);
        if (received) { *received = got; }
        if (overlapped) {
            const HANDLE event = overlapped->hEvent;
            const auto status = error == ERROR_SUCCESS ? NT_SUCCESS :
                VirtualFileAsync::ReadStatus(error, count, got);
            VirtualFileAsync::Of(overlapped).Publish(status, got);
            Signal(event);
        }
        return Result(error);
    }

    static LONG NTAPI NativeRead(HANDLE handle, HANDLE event, void* apc, void* context,
                                IoStatus* iosb, void* buffer, ULONG count,
                                LARGE_INTEGER* offset, ULONG* key) {
        auto file = Handles::Find(handle);
        if (!file) {
            return _ntRead(handle, event, apc, context, iosb, buffer, count, offset, key);
        }
        if (!iosb || apc || key || (offset && offset->QuadPart < 0 && offset->QuadPart != -2)) {
            return Status(iosb, NT_INVALID);
        }
        std::optional<std::uint64_t> position;
        if (offset && offset->QuadPart >= 0) {
            position = static_cast<std::uint64_t>(offset->QuadPart);
        }
        if (file->overlapped) {
            if (!position) { return Status(iosb, NT_INVALID); }
            const VirtualFileAsync::Target target{iosb, &iosb->status, &iosb->information};
            return VirtualFileAsync::Submit(file, target, buffer, count, *position, event, context, context == nullptr);
        }
        DWORD received = 0;
        const auto error = Handles::Read(*file, buffer, count, position, true, received);
        const auto status = VirtualFileAsync::ReadStatus(error, count, received);
        Status(iosb, status, received);
        Signal(event);
        return status;
    }

    static BOOL WINAPI SeekEx(HANDLE handle, LARGE_INTEGER distance, LARGE_INTEGER* result, DWORD method) {
        auto file = Handles::Find(handle);
        if (!file) {
            return SetFilePointerEx(handle, distance, result, method);
        }
        std::uint64_t position = 0;
        const auto error = Handles::Seek(*file, distance.QuadPart, method, position);
        if (error == ERROR_SUCCESS && result) {
            result->QuadPart = static_cast<LONGLONG>(position);
        }
        return Result(error);
    }

    static DWORD WINAPI Seek(HANDLE handle, LONG low, LONG* high, DWORD method) {
        auto file = Handles::Find(handle);
        if (!file) {
            return SetFilePointer(handle, low, high, method);
        }
        LARGE_INTEGER distance{};
        distance.QuadPart = low;
        if (high) {
            distance.LowPart = static_cast<DWORD>(low);
            distance.HighPart = *high;
        }
        std::uint64_t position = 0;
        const auto error = Handles::Seek(*file, distance.QuadPart, method, position, high ? INT64_MAX : UINT32_MAX);
        SetLastError(error);
        if (error != ERROR_SUCCESS) {
            return INVALID_SET_FILE_POINTER;
        }
        if (high) { *high = static_cast<LONG>(position >> 32); }
        return static_cast<DWORD>(position);
    }

    static BOOL WINAPI SizeEx(HANDLE handle, LARGE_INTEGER* size) {
        auto file = Handles::Find(handle);
        if (!file) { return GetFileSizeEx(handle, size); }
        if (!size) { return Result(ERROR_INVALID_PARAMETER); }
        size->QuadPart = file->source->Length();
        return TRUE;
    }

    static DWORD WINAPI Size(HANDLE handle, DWORD* high) {
        auto file = Handles::Find(handle);
        if (!file) { return GetFileSize(handle, high); }
        if (high) { *high = 0; }
        SetLastError(ERROR_SUCCESS);
        return file->source->Length();
    }

    static DWORD WINAPI Type(HANDLE handle) {
        if (Handles::Find(handle)) {
            SetLastError(ERROR_SUCCESS);
            return FILE_TYPE_DISK;
        }
        return GetFileType(handle);
    }

    static BOOL WINAPI Information(HANDLE handle, BY_HANDLE_FILE_INFORMATION* info) {
        auto file = Handles::Find(handle);
        if (!file) { return GetFileInformationByHandle(handle, info); }
        if (!info) { return Result(ERROR_INVALID_PARAMETER); }
        *info = {};
        info->dwFileAttributes = FILE_ATTRIBUTE_READONLY | FILE_ATTRIBUTE_ARCHIVE;
        info->nFileSizeLow = file->source->Length();
        info->nNumberOfLinks = 1;
        info->dwVolumeSerialNumber = 0x575247;
        const auto id = static_cast<std::uint64_t>(reinterpret_cast<uintptr_t>(file->source.get()));
        info->nFileIndexHigh = static_cast<DWORD>(id >> 32);
        info->nFileIndexLow = static_cast<DWORD>(id);
        return TRUE;
    }

    static BOOL WINAPI Time(HANDLE handle, FILETIME* creation, FILETIME* access, FILETIME* write) {
        if (!Handles::Find(handle)) { return GetFileTime(handle, creation, access, write); }
        if (creation) { *creation = {}; }
        if (access) { *access = {}; }
        if (write) { *write = {}; }
        return TRUE;
    }

    template<typename T>
    static BOOL Info(void* output, DWORD length, const T& value) noexcept {
        if (!output || length < sizeof(T)) {
            return Result(ERROR_INSUFFICIENT_BUFFER);
        }
        std::memcpy(output, &value, sizeof(T));
        return TRUE;
    }

    static BOOL WINAPI InformationEx(HANDLE handle, FILE_INFO_BY_HANDLE_CLASS type, void* info, DWORD length) {
        auto file = Handles::Find(handle);
        if (!file) { return GetFileInformationByHandleEx(handle, type, info, length); }
        switch (type) {
            case FileBasicInfo: {
                FILE_BASIC_INFO value{};
                value.FileAttributes = FILE_ATTRIBUTE_READONLY | FILE_ATTRIBUTE_ARCHIVE;
                return Info(info, length, value);
            }
            case FileStandardInfo: {
                FILE_STANDARD_INFO value{};
                value.AllocationSize.QuadPart = value.EndOfFile.QuadPart = file->source->Length();
                value.NumberOfLinks = 1;
                return Info(info, length, value);
            }
            case FileAttributeTagInfo: {
                FILE_ATTRIBUTE_TAG_INFO value{};
                value.FileAttributes = FILE_ATTRIBUTE_READONLY | FILE_ATTRIBUTE_ARCHIVE;
                return Info(info, length, value);
            }
            case FileNameInfo: {
                const auto bytes = file->path.size() * sizeof(wchar_t);
                const auto header = offsetof(FILE_NAME_INFO, FileName);
                if (!info || length < header + bytes) {
                    return Result(ERROR_INSUFFICIENT_BUFFER);
                }
                auto* value = static_cast<FILE_NAME_INFO*>(info);
                value->FileNameLength = static_cast<DWORD>(bytes);
                std::memcpy(value->FileName, file->path.data(), bytes);
                return TRUE;
            }
            default:
                return Result(ERROR_NOT_SUPPORTED);
        }
    }

    struct NativeBasic {
        LARGE_INTEGER creation, access, write, change;
        ULONG attributes;
    };
    struct NativeStandard {
        LARGE_INTEGER allocation, length;
        ULONG links;
        BOOLEAN deletePending, directory;
    };
    struct NativeNetwork {
        LARGE_INTEGER creation, access, write, change, allocation, length;
        ULONG attributes;
    };
    struct NativePosition { LARGE_INTEGER position; };

    template<typename T>
    static LONG NativeInfo(IoStatus* iosb, void* output, ULONG length, const T& value) noexcept {
        if (!output || length < sizeof(T)) {
            return Status(iosb, NT_LENGTH);
        }
        std::memcpy(output, &value, sizeof(T));
        return Status(iosb, NT_SUCCESS, sizeof(T));
    }

    static LONG NTAPI NativeQuery(HANDLE handle, IoStatus* iosb, void* info, ULONG length, ULONG type) {
        auto file = Handles::Find(handle);
        if (!file) { return _ntQuery(handle, iosb, info, length, type); }
        switch (type) {
            case 4: {
                NativeBasic value{};
                value.attributes = FILE_ATTRIBUTE_READONLY | FILE_ATTRIBUTE_ARCHIVE;
                return NativeInfo(iosb, info, length, value);
            }
            case 5: {
                NativeStandard value{};
                value.allocation.QuadPart = value.length.QuadPart = file->source->Length();
                value.links = 1;
                return NativeInfo(iosb, info, length, value);
            }
            case 6: {
                LARGE_INTEGER id{};
                id.QuadPart = reinterpret_cast<uintptr_t>(file->source.get());
                return NativeInfo(iosb, info, length, id);
            }
            case 9: {
                const auto bytes = file->path.size() * sizeof(wchar_t);
                if (!info || length < sizeof(ULONG) + bytes) {
                    return Status(iosb, NT_LENGTH);
                }
                const auto size = static_cast<ULONG>(bytes);
                std::memcpy(info, &size, sizeof(size));
                std::memcpy(static_cast<std::uint8_t*>(info) + sizeof(size), file->path.data(), bytes);
                return Status(iosb, NT_SUCCESS, sizeof(size) + bytes);
            }
            case 14: {
                NativePosition value{};
                value.position.QuadPart = static_cast<LONGLONG>(Handles::Position(*file));
                return NativeInfo(iosb, info, length, value);
            }
            case 34: {
                NativeNetwork value{};
                value.attributes = FILE_ATTRIBUTE_READONLY | FILE_ATTRIBUTE_ARCHIVE;
                value.allocation.QuadPart = value.length.QuadPart = file->source->Length();
                return NativeInfo(iosb, info, length, value);
            }
            default:
                return Status(iosb, NT_UNSUPPORTED);
        }
    }

    static LONG NTAPI NativeSet(HANDLE handle, IoStatus* iosb, void* info, ULONG length, ULONG type) {
        auto file = Handles::Find(handle);
        if (!file) { return _ntSet(handle, iosb, info, length, type); }
        if (type == 30) {
            struct CompletionInformation { HANDLE port; void* key; };
            if (!info || length < sizeof(CompletionInformation)) { return Status(iosb, NT_LENGTH); }
            CompletionInformation value{};
            std::memcpy(&value, info, sizeof(value));
            if (!value.port || !VirtualFileAsync::ValidPort(value.port)) {
                return Status(iosb, NT_INVALID);
            }
            const HANDLE port = Handles::Associate(*file, value.port, reinterpret_cast<ULONG_PTR>(value.key), 0);
            return Status(iosb, port ? NT_SUCCESS : NT_INVALID);
        }
        if (type == 41) {
            ULONG flags = 0;
            if (!info || length < sizeof(flags)) { return Status(iosb, NT_LENGTH); }
            std::memcpy(&flags, info, sizeof(flags));
            return Status(iosb, flags <= UCHAR_MAX && Handles::NotificationModes(*file, static_cast<UCHAR>(flags))
                ? NT_SUCCESS : NT_INVALID);
        }
        if (type != 14) { return Status(iosb, NT_ACCESS); }
        if (!info || length < sizeof(NativePosition)) { return Status(iosb, NT_LENGTH); }
        NativePosition input{};
        std::memcpy(&input, info, sizeof(input));
        std::uint64_t result = 0;
        const auto error = Handles::Seek(*file, input.position.QuadPart, FILE_BEGIN, result);
        return Status(iosb, error == ERROR_SUCCESS ? NT_SUCCESS : NT_INVALID);
    }

    static LONG NTAPI NativeClose(HANDLE handle) {
        LONG status = NT_INVALID;
        DWORD error = ERROR_SUCCESS;
        auto retired = Handles::Retire(handle, [&] {
            status = _ntClose(handle);
            error = GetLastError();
            return status >= 0;
        });
        if (retired) {
            VirtualFileAsync::Cancel(retired, nullptr);
            retired.reset();
        }
        SetLastError(error);
        return status;
    }

    static BOOL WINAPI Duplicate(HANDLE sourceProcess, HANDLE source, HANDLE destinationProcess,
                                 HANDLE* result, DWORD access, BOOL inherit, DWORD options) {
        auto duplication = Handles::Duplicate(sourceProcess, source, destinationProcess,
            access, inherit, options, result != nullptr);
        if (duplication.retired) {
            VirtualFileAsync::Cancel(duplication.retired, nullptr);
            duplication.retired.reset();
        }
        if (duplication.succeeded && result && destinationProcess) {
            *result = duplication.handle;
        }
        SetLastError(duplication.error);
        return duplication.succeeded;
    }

    static BOOL WINAPI OverlappedResult(HANDLE handle, OVERLAPPED* overlap, DWORD* received, BOOL wait) {
        auto file = Handles::Find(handle);
        if (!file) { return GetOverlappedResult(handle, overlap, received, wait); }
        if (!overlap || !received) { return Result(ERROR_INVALID_PARAMETER); }
        return Result(VirtualFileAsync::Result(file, VirtualFileAsync::Of(overlap), *received, wait != FALSE));
    }

    static HANDLE WINAPI MappingW(HANDLE handle, SECURITY_ATTRIBUTES* attributes, DWORD protection,
                                  DWORD high, DWORD low, LPCWSTR name) {
        if (!Handles::Find(handle)) { return CreateFileMappingW(handle, attributes, protection, high, low, name); }
        SetLastError(ERROR_NOT_SUPPORTED);
        return nullptr;
    }

    static HANDLE WINAPI MappingA(HANDLE handle, SECURITY_ATTRIBUTES* attributes, DWORD protection,
                                  DWORD high, DWORD low, LPCSTR name) {
        if (!Handles::Find(handle)) { return CreateFileMappingA(handle, attributes, protection, high, low, name); }
        SetLastError(ERROR_NOT_SUPPORTED);
        return nullptr;
    }

    static HANDLE WINAPI CompletionPort(HANDLE handle, HANDLE port, ULONG_PTR key, DWORD concurrency) {
        auto file = Handles::Find(handle);
        if (!file) { return CreateIoCompletionPort(handle, port, key, concurrency); }
        if (!VirtualFileAsync::ValidPort(port)) {
            SetLastError(ERROR_INVALID_HANDLE);
            return nullptr;
        }
        return Handles::Associate(*file, port, key, concurrency);
    }

    static BOOL WINAPI NotificationModes(HANDLE handle, UCHAR modes) {
        auto file = Handles::Find(handle);
        return file ? Handles::NotificationModes(*file, modes)
            : SetFileCompletionNotificationModes(handle, modes);
    }

    static BOOL WINAPI Cancel(HANDLE handle) {
        auto file = Handles::Find(handle);
        if (!file) { return CancelIo(handle); }
        VirtualFileAsync::Cancel(file, nullptr, GetCurrentThreadId());
        return TRUE;
    }

    static BOOL WINAPI CancelEx(HANDLE handle, OVERLAPPED* overlap) {
        auto file = Handles::Find(handle);
        if (!file) { return CancelIoEx(handle, overlap); }
        return Result(VirtualFileAsync::Cancel(file, overlap) ? ERROR_SUCCESS : ERROR_NOT_FOUND);
    }

public:
    static BOOL Close(HANDLE handle) {
        BOOL result = FALSE;
        DWORD error = ERROR_SUCCESS;
        auto retired = Handles::Retire(handle, [&] {
            result = realCloseHandle(handle);
            error = GetLastError();
            return result != FALSE;
        });
        if (retired) {
            VirtualFileAsync::Cancel(retired, nullptr);
            retired.reset();
        }
        SetLastError(error);
        return result;
    }

    static bool Owns(const char* name) noexcept {
        static constexpr const char* names[] = {
            "ReadFile", "NtReadFile", "SetFilePointer", "SetFilePointerEx",
            "GetFileSize", "GetFileSizeEx", "GetFileType", "GetFileTime",
            "GetFileInformationByHandle", "GetFileInformationByHandleEx",
            "NtQueryInformationFile", "NtSetInformationFile", "NtClose", "DuplicateHandle",
            "GetOverlappedResult", "CreateFileMappingW", "CreateFileMappingA", "CreateIoCompletionPort",
            "SetFileCompletionNotificationModes", "CancelIo", "CancelIoEx"
        };
        return VirtualFileCompletionHooks::Owns(name)
            || std::any_of(std::begin(names), std::end(names), [&](const char* candidate) {
            return std::strcmp(name, candidate) == 0;
        });
    }

    static void Install() {
        VirtualFileAsync::Initialize();
        VirtualFileCompletionHooks::Install();
        const auto ntdll = GetModuleHandleW(L"ntdll.dll");
        _ntRead = reinterpret_cast<NtRead>(GetProcAddress(ntdll, "NtReadFile"));
        _ntQuery = reinterpret_cast<NtQuery>(GetProcAddress(ntdll, "NtQueryInformationFile"));
        _ntSet = reinterpret_cast<NtSet>(GetProcAddress(ntdll, "NtSetInformationFile"));
        _ntClose = reinterpret_cast<NtClose>(GetProcAddress(ntdll, "NtClose"));
        if (!_ntRead || !_ntQuery || !_ntSet || !_ntClose) {
            throw std::runtime_error("Native virtual file services are unavailable");
        }
        const auto hook = [](const char* name, auto function) {
            wrg_hook_all(name, reinterpret_cast<void*>(function));
        };
        hook("ReadFile", &Read);
        hook("NtReadFile", &NativeRead);
        hook("SetFilePointer", &Seek);
        hook("SetFilePointerEx", &SeekEx);
        hook("GetFileSize", &Size);
        hook("GetFileSizeEx", &SizeEx);
        hook("GetFileType", &Type);
        hook("GetFileTime", &Time);
        hook("GetFileInformationByHandle", &Information);
        hook("GetFileInformationByHandleEx", &InformationEx);
        hook("NtQueryInformationFile", &NativeQuery);
        hook("NtSetInformationFile", &NativeSet);
        hook("NtClose", &NativeClose);
        hook("DuplicateHandle", &Duplicate);
        hook("GetOverlappedResult", &OverlappedResult);
        hook("CreateFileMappingW", &MappingW);
        hook("CreateFileMappingA", &MappingA);
        hook("CreateIoCompletionPort", &CompletionPort);
        hook("SetFileCompletionNotificationModes", &NotificationModes);
        hook("CancelIo", &Cancel);
        hook("CancelIoEx", &CancelEx);
    }
};

}
