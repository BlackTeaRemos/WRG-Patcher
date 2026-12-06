#pragma once

#include "VirtualFile.h"
#include "../../../internal.h"
#include <map>
#include <mutex>
#include <atomic>
#include <limits>
#include <optional>
#include <string>
#include <cstring>
#include <cassert>

namespace wrg::ndf {

class VirtualFileHandles final {
public:
    struct OpenFile {
        std::shared_ptr<const VirtualFile> source;
        std::wstring path;
        bool overlapped = false;
        std::uint64_t position = 0;
        HANDLE signalEvent = nullptr;
        std::atomic<bool> closing{false};
        std::size_t handles = 0;
        HANDLE completionPort = nullptr;
        ULONG_PTR completionKey = 0;
        UCHAR notificationModes = 0;
        std::mutex mutex;
        ~OpenFile() {
            if (completionPort) {
                realCloseHandle(completionPort);
            }
            if (signalEvent) {
                realCloseHandle(signalEvent);
            }
        }
    };

    static HANDLE Open(std::shared_ptr<const VirtualFile> source, const wchar_t* path,
                       DWORD flags, bool inherit) {
        if (!source) {
            SetLastError(ERROR_INVALID_PARAMETER);
            return INVALID_HANDLE_VALUE;
        }
        SECURITY_ATTRIBUTES attributes{sizeof(SECURITY_ATTRIBUTES), nullptr, inherit ? TRUE : FALSE};
        const HANDLE token = CreateEventW(&attributes, TRUE, TRUE, nullptr);
        if (!token) {
            return INVALID_HANDLE_VALUE;
        }
        try {
            auto file = std::make_shared<OpenFile>();
            file->source = std::move(source);
            file->path = path;
            file->overlapped = (flags & FILE_FLAG_OVERLAPPED) != 0;
            if (!DuplicateHandle(GetCurrentProcess(), token, GetCurrentProcess(),
                    &file->signalEvent, 0, FALSE, DUPLICATE_SAME_ACCESS)) {
                const auto error = GetLastError();
                realCloseHandle(token);
                SetLastError(error);
                return INVALID_HANDLE_VALUE;
            }
            file->handles = 1;
            const std::lock_guard lock(RegistryMutex());
            if (!Files().emplace(token, std::move(file)).second) {
                throw std::logic_error("Duplicate virtual handle identity");
            }
            return token;
        } catch (...) {
            realCloseHandle(token);
            SetLastError(ERROR_NOT_ENOUGH_MEMORY);
            return INVALID_HANDLE_VALUE;
        }
    }

    static std::shared_ptr<OpenFile> Find(HANDLE handle) {
        const std::lock_guard lock(RegistryMutex());
        const auto found = Files().find(handle);
        return found == Files().end() ? nullptr : found->second;
    }

    template<typename CloseOperation>
    static std::shared_ptr<OpenFile> Retire(HANDLE handle, CloseOperation close) {
        const std::lock_guard lock(RegistryMutex());
        return close() ? RemoveLocked(handle) : nullptr;
    }

    struct Duplication {
        BOOL succeeded = FALSE;
        DWORD error = ERROR_SUCCESS;
        HANDLE handle = nullptr;
        std::shared_ptr<OpenFile> retired;
    };

    static Duplication Duplicate(HANDLE sourceProcess, HANDLE source, HANDLE destinationProcess,
                                 DWORD access, BOOL inherit, DWORD options, bool resultRequested) {
        Duplication result;
        std::unique_lock lock(RegistryMutex());
        const auto found = IsCurrentProcess(sourceProcess)
            ? Files().find(source) : Files().end();
        if (found == Files().end()) {
            lock.unlock();
            result.succeeded = ::DuplicateHandle(sourceProcess, source, destinationProcess,
                resultRequested ? &result.handle : nullptr, access, inherit, options);
            result.error = GetLastError();
            return result;
        }

        const auto file = found->second;
        const bool closeSource = (options & DUPLICATE_CLOSE_SOURCE) != 0;
        const bool closeOnly = closeSource && !destinationProcess;
        constexpr DWORD SUPPORTED_OPTIONS = DUPLICATE_CLOSE_SOURCE | DUPLICATE_SAME_ACCESS;
        if (options & ~SUPPORTED_OPTIONS) {
            result.error = ERROR_INVALID_PARAMETER;
        } else if (closeOnly) {
            result.succeeded = TRUE;
        } else if (!resultRequested || !IsCurrentProcess(destinationProcess)) {
            result.error = ERROR_NOT_SUPPORTED;
        } else {
            result.succeeded = ::DuplicateHandle(sourceProcess, source, destinationProcess,
                &result.handle, access, inherit, options & ~DUPLICATE_CLOSE_SOURCE);
            result.error = result.succeeded ? ERROR_SUCCESS : GetLastError();
            if (result.succeeded) {
                try {
                    result.succeeded = Files().emplace(result.handle, file).second;
                    if (result.succeeded) {
                        ++file->handles;
                    } else {
                        result.error = ERROR_INVALID_HANDLE;
                    }
                } catch (...) {
                    result.succeeded = FALSE;
                    result.error = ERROR_NOT_ENOUGH_MEMORY;
                }
                if (!result.succeeded) {
                    realCloseHandle(result.handle);
                    result.handle = nullptr;
                }
            }
        }

        if (closeSource) {
            const BOOL closed = ::DuplicateHandle(sourceProcess, source, nullptr,
                nullptr, 0, FALSE, DUPLICATE_CLOSE_SOURCE);
            const DWORD error = closed ? ERROR_SUCCESS : GetLastError();
            if (closed) {
                result.retired = RemoveLocked(source);
            } else if (result.succeeded) {
                if (result.handle) {
                    realCloseHandle(result.handle);
                    RemoveLocked(result.handle);
                    result.handle = nullptr;
                }
                result.succeeded = FALSE;
                result.error = error;
            }
        }
        return result;
    }

    static void Attributes(const VirtualFile& source, WIN32_FILE_ATTRIBUTE_DATA& info) noexcept {
        info = {};
        info.dwFileAttributes = FILE_ATTRIBUTE_READONLY | FILE_ATTRIBUTE_ARCHIVE;
        info.nFileSizeLow = source.Length();
    }

    static DWORD Read(OpenFile& file, void* buffer, DWORD count,
                      std::optional<std::uint64_t> explicitOffset,
                      bool advance, DWORD& received) noexcept {
        received = 0;
        if (!buffer && count) {
            return ERROR_INVALID_PARAMETER;
        }
        try {
            std::unique_lock lock(file.mutex, std::defer_lock);
            if (advance || !explicitOffset) { lock.lock(); }
            const auto offset = explicitOffset ? *explicitOffset : file.position;
            const auto length = file.source->Length();
            if (offset < length && count) {
                received = (std::min)(count, static_cast<DWORD>(length - static_cast<std::uint32_t>(offset)));
                file.source->Read(static_cast<std::uint32_t>(offset),
                    {static_cast<std::uint8_t*>(buffer), received});
            }
            if (advance) {
                file.position = offset + received;
            }
            return ERROR_SUCCESS;
        } catch (const std::bad_alloc&) {
            received = 0;
            return ERROR_NOT_ENOUGH_MEMORY;
        } catch (...) {
            received = 0;
            return ERROR_READ_FAULT;
        }
    }

    static DWORD Seek(OpenFile& file, std::int64_t distance, DWORD method,
                      std::uint64_t& position, std::uint64_t maximum = INT64_MAX) noexcept {
        const std::lock_guard lock(file.mutex);
        const auto base = method == FILE_BEGIN ? std::uint64_t{0} :
            method == FILE_CURRENT ? file.position :
            method == FILE_END ? file.source->Length() : UINT64_MAX;
        if (base == UINT64_MAX) {
            return ERROR_INVALID_PARAMETER;
        }
        if (distance < 0) {
            const auto magnitude = static_cast<std::uint64_t>(-(distance + 1)) + 1;
            if (magnitude > base) {
                return ERROR_NEGATIVE_SEEK;
            }
            position = base - magnitude;
        } else {
            if (static_cast<std::uint64_t>(distance) > UINT64_MAX - base) {
                return ERROR_INVALID_PARAMETER;
            }
            position = base + static_cast<std::uint64_t>(distance);
        }
        if (position > maximum) {
            return ERROR_INVALID_PARAMETER;
        }
        file.position = position;
        return ERROR_SUCCESS;
    }

    struct Completion {
        HANDLE port;
        ULONG_PTR key;
        UCHAR modes;
    };

    static Completion CompletionFor(OpenFile& file) noexcept {
        const std::lock_guard lock(file.mutex);
        return {file.completionPort, file.completionKey, file.notificationModes};
    }

    static HANDLE Associate(OpenFile& file, HANDLE port, ULONG_PTR key, DWORD concurrency) noexcept {
        const std::lock_guard lock(file.mutex);
        if (!file.overlapped || file.completionPort) {
            SetLastError(ERROR_INVALID_PARAMETER);
            return nullptr;
        }
        const bool created = !port;
        if (created) {
            port = CreateIoCompletionPort(INVALID_HANDLE_VALUE, nullptr, 0, concurrency);
            if (!port) {
                return nullptr;
            }
        }
        HANDLE lease = nullptr;
        if (!DuplicateHandle(GetCurrentProcess(), port, GetCurrentProcess(), &lease,
                             0, FALSE, DUPLICATE_SAME_ACCESS)) {
            const DWORD error = GetLastError();
            if (created) {
                realCloseHandle(port);
            }
            SetLastError(error);
            return nullptr;
        }
        file.completionPort = lease;
        file.completionKey = key;
        return port;
    }

    static BOOL NotificationModes(OpenFile& file, UCHAR modes) noexcept {
        constexpr UCHAR supported = FILE_SKIP_COMPLETION_PORT_ON_SUCCESS | FILE_SKIP_SET_EVENT_ON_HANDLE;
        if (modes & ~supported) {
            SetLastError(ERROR_INVALID_PARAMETER);
            return FALSE;
        }
        const std::lock_guard lock(file.mutex);
        file.notificationModes |= modes;
        return TRUE;
    }

    static std::uint64_t Position(OpenFile& file) noexcept {
        const std::lock_guard lock(file.mutex);
        return file.position;
    }

private:
    static bool IsCurrentProcess(HANDLE process) noexcept {
        if (process == GetCurrentProcess()) { return true; }
        using CompareHandles = BOOL (WINAPI*)(HANDLE, HANDLE);
        static const auto compare = []() {
            const auto module = GetModuleHandleW(L"kernelbase.dll");
            return module ? reinterpret_cast<CompareHandles>(GetProcAddress(module, "CompareObjectHandles")) : nullptr;
        }();
        return compare ? compare(process, GetCurrentProcess()) != FALSE
            : GetProcessId(process) == GetCurrentProcessId();
    }

    static std::shared_ptr<OpenFile> RemoveLocked(HANDLE handle) {
        const auto found = Files().find(handle);
        if (found == Files().end()) { return {}; }
        auto file = found->second;
        assert(file->handles != 0);
        Files().erase(found);
        if (--file->handles == 0) {
            file->closing.store(true, std::memory_order_release);
            return file;
        }
        return {};
    }

    static std::mutex& RegistryMutex() {
        static auto* mutex = new std::mutex;
        return *mutex;
    }

    static std::map<HANDLE, std::shared_ptr<OpenFile>>& Files() {
        static auto* files = new std::map<HANDLE, std::shared_ptr<OpenFile>>;
        return *files;
    }
};

}
