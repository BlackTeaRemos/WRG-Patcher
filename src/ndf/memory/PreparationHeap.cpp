#include "PreparationHeap.h"

#include <windows.h>
#include <intrin.h>
#include <atomic>
#include <cstdint>
#include <limits>
#include <new>

namespace wrg::ndf::memory {

struct PreparationHeap::Owner {
    explicit Owner(HANDLE value) noexcept : _heap(value) {}

    HANDLE _heap;
    std::atomic<std::size_t> _references{1};
    std::atomic<std::size_t> _blocks{0};
    std::atomic<std::size_t> _bytes{0};
};

thread_local PreparationHeap::Route *PreparationHeap::_active = nullptr;

namespace {
std::atomic<std::size_t> _created{0};
std::atomic<std::size_t> _destroyed{0};
}

namespace detail {

struct PreparationAllocator final {
    using Owner = PreparationHeap::Owner;

    struct Header {
        Owner *_owner;
        void *_raw;
        std::size_t _bytes;
    };

#ifdef __STDCPP_DEFAULT_NEW_ALIGNMENT__
    static constexpr std::size_t DEFAULT_ALIGNMENT = alignof(std::max_align_t) > __STDCPP_DEFAULT_NEW_ALIGNMENT__
                                                         ? alignof(std::max_align_t)
                                                         : __STDCPP_DEFAULT_NEW_ALIGNMENT__;
#else
    static constexpr std::size_t DEFAULT_ALIGNMENT = alignof(std::max_align_t);
#endif

    static Owner *CreateOwner() {
        void *storage = HeapAlloc(GetProcessHeap(), 0, sizeof(Owner));
        if (!storage) {
            throw std::bad_alloc{};
        }
        const auto heap = HeapCreate(0, 0, 0);
        if (!heap) {
            if (!HeapFree(GetProcessHeap(), 0, storage)) {
                __fastfail(FAST_FAIL_FATAL_APP_EXIT);
            }
            throw std::bad_alloc{};
        }
        auto *owner = ::new (storage) Owner(heap);
        _created.fetch_add(1, std::memory_order_relaxed);
        return owner;
    }

    static void ReleaseOwner(Owner *owner) noexcept {
        if (owner->_references.fetch_sub(1, std::memory_order_acq_rel) != 1) {
            return;
        }
        if (owner->_blocks.load(std::memory_order_relaxed) != 0) {
            __fastfail(FAST_FAIL_FATAL_APP_EXIT);
        }
        const auto heap = owner->_heap;
        if (!HeapDestroy(heap)) {
            __fastfail(FAST_FAIL_FATAL_APP_EXIT);
        }
        _destroyed.fetch_add(1, std::memory_order_relaxed);
        owner->~Owner();
        if (!HeapFree(GetProcessHeap(), 0, owner)) {
            __fastfail(FAST_FAIL_FATAL_APP_EXIT);
        }
    }

    static Owner *Current() noexcept {
        auto *route = PreparationHeap::_active;
        while (route && !route->_enabled) {
            route = route->_previous;
        }
        return route ? route->_owner : nullptr;
    }

    static void *TryAllocate(std::size_t requested, std::size_t alignment) noexcept {
        if (!alignment || (alignment & (alignment - 1))) {
            return nullptr;
        }
        if (alignment < alignof(Header)) {
            alignment = alignof(Header);
        }
        const auto bytes = requested ? requested : std::size_t{1};
        constexpr auto MAXIMUM = (std::numeric_limits<std::size_t>::max)();
        constexpr std::size_t HEAP_ALIGNMENT = MEMORY_ALLOCATION_ALIGNMENT;
        std::size_t overhead = sizeof(Header);
        if (alignment <= HEAP_ALIGNMENT) {
            overhead = (overhead + alignment - 1) & ~(alignment - 1);
        } else {
            overhead = (overhead + HEAP_ALIGNMENT - 1) & ~(HEAP_ALIGNMENT - 1);
            const auto padding = alignment - HEAP_ALIGNMENT;
            if (padding > MAXIMUM - overhead) {
                return nullptr;
            }
            overhead += padding;
        }
        if (bytes > MAXIMUM - overhead) {
            return nullptr;
        }

        auto *owner = Current();
        const auto heap = owner ? owner->_heap : GetProcessHeap();
        void *raw = HeapAlloc(heap, 0, bytes + overhead);
        if (!raw) {
            return nullptr;
        }
        const auto first = reinterpret_cast<std::uintptr_t>(raw) + sizeof(Header);
        const auto padding = (alignment - (first & (alignment - 1))) & (alignment - 1);
        auto *payload = static_cast<unsigned char *>(raw) + sizeof(Header) + padding;
        ::new (static_cast<void *>(payload - sizeof(Header))) Header{owner, raw, bytes};
        if (owner) {
            owner->_references.fetch_add(1, std::memory_order_relaxed);
            owner->_blocks.fetch_add(1, std::memory_order_relaxed);
            owner->_bytes.fetch_add(bytes, std::memory_order_relaxed);
        }
        return payload;
    }

    static void *Allocate(std::size_t bytes, std::size_t alignment) {
        for (;;) {
            if (void *result = TryAllocate(bytes, alignment)) {
                return result;
            }
            const auto handler = std::get_new_handler();
            if (!handler) {
                throw std::bad_alloc{};
            }
            PreparationHeap::Persistent persistent;
            handler();
        }
    }

    static void *AllocateNothrow(std::size_t bytes, std::size_t alignment) noexcept {
        try {
            return Allocate(bytes, alignment);
        } catch (...) {
            return nullptr;
        }
    }

    static void Free(void *pointer) noexcept {
        if (!pointer) {
            return;
        }
        const auto header =
            *reinterpret_cast<const Header *>(static_cast<const unsigned char *>(pointer) - sizeof(Header));
        const auto heap = header._owner ? header._owner->_heap : GetProcessHeap();
        if (!HeapFree(heap, 0, header._raw)) {
            __fastfail(FAST_FAIL_FATAL_APP_EXIT);
        }
        if (header._owner) {
            header._owner->_bytes.fetch_sub(header._bytes, std::memory_order_relaxed);
            header._owner->_blocks.fetch_sub(1, std::memory_order_relaxed);
            ReleaseOwner(header._owner);
        }
    }
};

}

PreparationHeap::Scope::Scope() {
    _route = {detail::PreparationAllocator::CreateOwner(), _active, true};
    _active = &_route;
}

PreparationHeap::Scope::~Scope() noexcept {
    if (_active != &_route) {
        __fastfail(FAST_FAIL_FATAL_APP_EXIT);
    }
    _active = _route._previous;
    detail::PreparationAllocator::ReleaseOwner(_route._owner);
}

void PreparationHeap::Scope::Activate() noexcept {
    _route._enabled = true;
}

void PreparationHeap::Scope::Deactivate() noexcept {
    _route._enabled = false;
}

PreparationHeap::RetainedMemory PreparationHeap::Scope::Retained() const noexcept {
    return {_route._owner->_blocks.load(std::memory_order_relaxed),
            _route._owner->_bytes.load(std::memory_order_relaxed)};
}

PreparationHeap::Persistent::Persistent() noexcept {
    _route = {nullptr, _active, true};
    _active = &_route;
}

PreparationHeap::Persistent::~Persistent() noexcept {
    if (_active != &_route) {
        __fastfail(FAST_FAIL_FATAL_APP_EXIT);
    }
    _active = _route._previous;
}

PreparationHeap::HeapStatistics PreparationHeap::Statistics() noexcept {
    return {_created.load(std::memory_order_relaxed), _destroyed.load(std::memory_order_relaxed)};
}

}

using wrg::ndf::memory::detail::PreparationAllocator;

void *operator new(std::size_t bytes) {
    return PreparationAllocator::Allocate(bytes, PreparationAllocator::DEFAULT_ALIGNMENT);
}

void *operator new[](std::size_t bytes) {
    return PreparationAllocator::Allocate(bytes, PreparationAllocator::DEFAULT_ALIGNMENT);
}

void *operator new(std::size_t bytes, std::align_val_t alignment) {
    return PreparationAllocator::Allocate(bytes, static_cast<std::size_t>(alignment));
}

void *operator new[](std::size_t bytes, std::align_val_t alignment) {
    return PreparationAllocator::Allocate(bytes, static_cast<std::size_t>(alignment));
}

void *operator new(std::size_t bytes, const std::nothrow_t &) noexcept {
    return PreparationAllocator::AllocateNothrow(bytes, PreparationAllocator::DEFAULT_ALIGNMENT);
}

void *operator new[](std::size_t bytes, const std::nothrow_t &) noexcept {
    return PreparationAllocator::AllocateNothrow(bytes, PreparationAllocator::DEFAULT_ALIGNMENT);
}

void *operator new(std::size_t bytes, std::align_val_t alignment, const std::nothrow_t &) noexcept {
    return PreparationAllocator::AllocateNothrow(bytes, static_cast<std::size_t>(alignment));
}

void *operator new[](std::size_t bytes, std::align_val_t alignment, const std::nothrow_t &) noexcept {
    return PreparationAllocator::AllocateNothrow(bytes, static_cast<std::size_t>(alignment));
}

void operator delete(void *pointer) noexcept {
    PreparationAllocator::Free(pointer);
}

void operator delete[](void *pointer) noexcept {
    PreparationAllocator::Free(pointer);
}

void operator delete(void *pointer, std::size_t) noexcept {
    PreparationAllocator::Free(pointer);
}

void operator delete[](void *pointer, std::size_t) noexcept {
    PreparationAllocator::Free(pointer);
}

void operator delete(void *pointer, std::align_val_t) noexcept {
    PreparationAllocator::Free(pointer);
}

void operator delete[](void *pointer, std::align_val_t) noexcept {
    PreparationAllocator::Free(pointer);
}

void operator delete(void *pointer, std::size_t, std::align_val_t) noexcept {
    PreparationAllocator::Free(pointer);
}

void operator delete[](void *pointer, std::size_t, std::align_val_t) noexcept {
    PreparationAllocator::Free(pointer);
}

void operator delete(void *pointer, const std::nothrow_t &) noexcept {
    PreparationAllocator::Free(pointer);
}

void operator delete[](void *pointer, const std::nothrow_t &) noexcept {
    PreparationAllocator::Free(pointer);
}

void operator delete(void *pointer, std::align_val_t, const std::nothrow_t &) noexcept {
    PreparationAllocator::Free(pointer);
}

void operator delete[](void *pointer, std::align_val_t, const std::nothrow_t &) noexcept {
    PreparationAllocator::Free(pointer);
}
