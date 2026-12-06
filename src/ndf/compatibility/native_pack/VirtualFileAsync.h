#pragma once

#include "VirtualFileHandles.h"
#include "../../../bootstrap/StartupFailure.h"
#include <condition_variable>
#include <cstddef>
#include <memory>
#include <type_traits>

namespace wrg::ndf {

class VirtualFileAsync final {
public:
    using Handles = VirtualFileHandles;
    using File = Handles::OpenFile;
    static constexpr LONG Success = 0;
    static constexpr LONG Pending = 0x103;
    static constexpr LONG EndOfFile = static_cast<LONG>(0xc0000011u);
    static constexpr LONG Invalid = static_cast<LONG>(0xc000000du);
    static constexpr LONG InvalidHandle = static_cast<LONG>(0xc0000008u);
    static constexpr LONG NoMemory = static_cast<LONG>(0xc0000017u);
    static constexpr LONG ReadFault = static_cast<LONG>(0xc0000185u);
    static constexpr LONG Cancelled = static_cast<LONG>(0xc0000120u);

    struct Target {
        void* identity;
        volatile LONG* status;
        ULONG_PTR* information;
        bool initializePendingStatus = false;

        LONG Status() const noexcept {
            return InterlockedCompareExchange(status, 0, 0);
        }
        void InitializePending() const noexcept {
            if (initializePendingStatus) {
                InterlockedExchange(status, Pending);
            }
        }
        void Publish(LONG value, ULONG_PTR bytes) const noexcept {
            *information = bytes;
            InterlockedExchange(status, value);
        }
    };

    static Target Of(OVERLAPPED* overlap) noexcept {
        static_assert(sizeof(ULONG_PTR) == sizeof(LONG), "Virtual file ABI requires x86");
        static_assert(offsetof(OVERLAPPED, Internal) == 0
            && offsetof(OVERLAPPED, InternalHigh) == sizeof(LONG),
            "Pending status and transfer information must be separate x86 fields");
        return {overlap, reinterpret_cast<volatile LONG*>(&overlap->Internal), &overlap->InternalHigh, true};
    }

    static void Initialize() { (void)GetState(); }

    static DWORD DosError(LONG status) noexcept {
        if (status == Success) { return ERROR_SUCCESS; }
        if (status == Pending) { return ERROR_IO_PENDING; }
        if (status == ReadFault) { return ERROR_READ_FAULT; }
        return GetState().toDos(status);
    }

    static LONG ReadStatus(DWORD error, DWORD count, DWORD received) noexcept {
        if (error == ERROR_SUCCESS) {
            return count && !received ? EndOfFile : Success;
        }
        if (error == ERROR_NOT_ENOUGH_MEMORY) { return NoMemory; }
        if (error == ERROR_INVALID_PARAMETER) { return Invalid; }
        return ReadFault;
    }

    static bool ValidPort(HANDLE port) noexcept {
        if (!port) { return true; }
        ULONG depth = 0;
        return GetState().query(port, 0, &depth, sizeof(depth), nullptr) >= 0;
    }

    static LONG Submit(const std::shared_ptr<File>& file, Target target,
                       void* buffer, DWORD count, std::uint64_t offset,
                       HANDLE event, void* context, bool suppressPort) noexcept {
        auto& state = GetState();
        const std::lock_guard lock(state.mutex);
        if (state.pending.contains(target.identity)) {
            return Invalid;
        }
        const auto fail = [&](LONG status) {
            target.Publish(status, 0);
            return status;
        };
        if ((!buffer && count) || offset > INT64_MAX) { return fail(Invalid); }
        if (file->closing.load(std::memory_order_acquire)) { return fail(InvalidHandle); }
        if (state.requests.size() >= MAXIMUM_PENDING) { return fail(NoMemory); }
        try {
            auto request = std::make_unique<Request>();
            request->file = file;
            request->target = target;
            request->buffer = buffer;
            request->count = count;
            request->offset = offset;
            request->context = context;
            request->thread = GetCurrentThreadId();
            request->completion = Handles::CompletionFor(*file);
            const auto tagged = reinterpret_cast<uintptr_t>(event);
            request->suppressPort = suppressPort;
            const auto actualEvent = reinterpret_cast<HANDLE>(tagged & ~uintptr_t{1});
            if (actualEvent && !DuplicateHandle(GetCurrentProcess(), actualEvent, GetCurrentProcess(),
                    &request->event, 0, FALSE, DUPLICATE_SAME_ACCESS)) {
                return fail(InvalidHandle);
            }
            request->deferred = request->completion.port && !request->suppressPort && !actualEvent;
            auto* raw = request.get();
            state.pending.emplace(target.identity, raw);
            try {
                state.requests.emplace(raw, std::move(request));
            } catch (...) {
                state.pending.erase(target.identity);
                throw;
            }
            if (raw->event && !ResetEvent(raw->event)) {
                state.pending.erase(target.identity);
                state.requests.erase(raw);
                return fail(InvalidHandle);
            }
            if (!(raw->completion.modes & FILE_SKIP_SET_EVENT_ON_HANDLE)) {
                ResetEvent(file->signalEvent);
            }
            target.InitializePending();
            if (!TrySubmitThreadpoolCallback(&Work, raw, &state.environment)) {
                state.pending.erase(target.identity);
                target.Publish(NoMemory, 0);
                Signal(*raw);
                state.requests.erase(raw);
                state.changed.notify_all();
                return NoMemory;
            }
            return Pending;
        } catch (...) {
            return fail(NoMemory);
        }
    }

    static DWORD Result(const std::shared_ptr<File>& file, Target target,
                        DWORD& received, bool wait) noexcept {
        auto& state = GetState();
        std::unique_lock lock(state.mutex);
        received = 0;
        if (target.Status() == Pending) {
            auto found = state.pending.find(target.identity);
            if (found == state.pending.end() || found->second->file != file) {
                return ERROR_INVALID_PARAMETER;
            }
            if (!wait) { return ERROR_IO_INCOMPLETE; }
            state.changed.wait(lock, [&] { return target.Status() != Pending; });
        }
        const auto status = target.Status();
        received = static_cast<DWORD>(*target.information);
        return DosError(status);
    }

    static bool Cancel(const std::shared_ptr<File>& file, void* identity, DWORD thread = 0) noexcept {
        auto& state = GetState();
        const std::lock_guard lock(state.mutex);
        bool found = false;
        for (const auto& [key, request] : state.pending) {
            if (!request->queued && request->file == file && (!identity || key == identity) &&
                (!thread || request->thread == thread)) {
                request->cancelled.store(true, std::memory_order_release);
                found = true;
            }
        }
        return found;
    }

    template<typename Key, typename Context>
    static void Complete(Key& key, Context*& context) noexcept {
        auto& state = GetState();
        const auto privateKey = reinterpret_cast<ULONG_PTR>(&state);
        if constexpr (std::is_pointer_v<Key>) {
            if (reinterpret_cast<ULONG_PTR>(key) != privateKey) { return; }
        } else if (key != privateKey) {
            return;
        }
        std::unique_ptr<Request> request;
        {
            const std::lock_guard lock(state.mutex);
            const auto found = state.requests.find(context);
            if (found == state.requests.end() || !found->second->queued) { return; }
            request = std::move(found->second);
            state.requests.erase(found);
            if constexpr (std::is_pointer_v<Key>) {
                key = reinterpret_cast<Key>(request->completion.key);
            } else {
                key = request->completion.key;
            }
            context = static_cast<Context*>(request->context);
            if (request->deferred) {
                state.pending.erase(request->target.identity);
                request->target.Publish(request->status, request->received);
                Signal(*request);
            }
        }
        state.changed.notify_all();
    }

private:
    static constexpr std::size_t MAXIMUM_PENDING = 4096;
    struct Request {
        std::shared_ptr<File> file;
        Target target{};
        void* buffer = nullptr;
        DWORD count = 0;
        std::uint64_t offset = 0;
        void* context = nullptr;
        DWORD thread = 0;
        Handles::Completion completion{};
        HANDLE event = nullptr;
        bool suppressPort = false;
        bool deferred = false;
        bool queued = false;
        LONG status = Pending;
        DWORD received = 0;
        std::atomic<bool> cancelled{false};
        ~Request() {
            if (event) { realCloseHandle(event); }
        }
    };

    using SetCompletion = LONG (NTAPI*)(HANDLE, void*, void*, LONG, ULONG_PTR);
    using QueryCompletion = LONG (NTAPI*)(HANDLE, ULONG, void*, ULONG, ULONG*);
    using ToDos = ULONG (NTAPI*)(LONG);

    struct State {
        std::mutex mutex;
        std::condition_variable changed;
        std::map<void*, Request*> pending;
        std::map<void*, std::unique_ptr<Request>> requests;
        PTP_POOL pool = nullptr;
        TP_CALLBACK_ENVIRON environment{};
        SetCompletion post = nullptr;
        QueryCompletion query = nullptr;
        ToDos toDos = nullptr;

        State() {
            auto ntdll = GetModuleHandleW(L"ntdll.dll");
            post = reinterpret_cast<SetCompletion>(GetProcAddress(ntdll, "NtSetIoCompletion"));
            query = reinterpret_cast<QueryCompletion>(GetProcAddress(ntdll, "NtQueryIoCompletion"));
            toDos = reinterpret_cast<ToDos>(GetProcAddress(ntdll, "RtlNtStatusToDosError"));
            if (!post || !query || !toDos) {
                throw std::runtime_error("Native completion-port services are unavailable");
            }
            pool = CreateThreadpool(nullptr);
            if (!pool) {
                throw std::runtime_error("Cannot initialize virtual file worker pool");
            }
            SetThreadpoolThreadMaximum(pool, 4);
            InitializeThreadpoolEnvironment(&environment);
            SetThreadpoolCallbackPool(&environment, pool);
        }
    };

    static State& GetState() {
        static auto* state = new State();
        return *state;
    }

    static void Signal(const Request& request) noexcept {
        if (request.event) {
            SetEvent(request.event);
        } else if (!(request.completion.modes & FILE_SKIP_SET_EVENT_ON_HANDLE)) {
            SetEvent(request.file->signalEvent);
        }
    }

    static VOID CALLBACK Work(PTP_CALLBACK_INSTANCE, void* context) noexcept {
        auto* request = static_cast<Request*>(context);
        DWORD received = 0;
        LONG status = Cancelled;
        if (!request->cancelled.load(std::memory_order_acquire)) {
            const auto error = Handles::Read(*request->file, request->buffer, request->count,
                                             request->offset, false, received);
            status = ReadStatus(error, request->count, received);
        }
        auto& state = GetState();
        std::unique_ptr<Request> finished;
        bool deliveryFailed = false;
        {
            const std::lock_guard lock(state.mutex);
            if (request->cancelled.load(std::memory_order_acquire)) {
                status = Cancelled;
                received = 0;
            }
            request->status = status;
            request->received = received;
            if (!request->deferred) {
                state.pending.erase(request->target.identity);
                request->target.Publish(status, received);
                Signal(*request);
            }
            if (request->completion.port && !request->suppressPort) {
                request->queued = true;
                const auto posted = state.post(request->completion.port, &state,
                    request, status, received);
                if (posted < 0) {
                    if (request->deferred) {
                        state.pending.erase(request->target.identity);
                        request->target.Publish(posted, 0);
                        Signal(*request);
                    }
                    deliveryFailed = true;
                }
            }
            if (!request->queued || deliveryFailed) {
                const auto found = state.requests.find(request);
                finished = std::move(found->second);
                state.requests.erase(found);
            }
        }
        state.changed.notify_all();
        if (deliveryFailed) {
            StartupFailure::Stop("Virtual archive I/O completion could not be delivered");
        }
    }
};

}
