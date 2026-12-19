#pragma once

#include <cstddef>

namespace wrg::ndf::memory {

namespace detail {
struct PreparationAllocator;
}

class PreparationHeap final {
    struct Owner;
    struct Route {
        Owner *_owner = nullptr;
        Route *_previous = nullptr;
        bool _enabled = true;
    };

public:
    struct RetainedMemory {
        std::size_t blocks;
        std::size_t bytes;
    };

    struct HeapStatistics {
        std::size_t created;
        std::size_t destroyed;
    };

    class Scope final {
    public:
        Scope();
        ~Scope() noexcept;
        Scope(const Scope &) = delete;
        Scope &operator=(const Scope &) = delete;
        Scope(Scope &&) = delete;
        Scope &operator=(Scope &&) = delete;

        void Activate() noexcept;
        void Deactivate() noexcept;
        RetainedMemory Retained() const noexcept;

    private:
        Route _route;
    };

    class Persistent final {
    public:
        Persistent() noexcept;
        ~Persistent() noexcept;
        Persistent(const Persistent &) = delete;
        Persistent &operator=(const Persistent &) = delete;
        Persistent(Persistent &&) = delete;
        Persistent &operator=(Persistent &&) = delete;

    private:
        Route _route;
    };

    static HeapStatistics Statistics() noexcept;

private:
    static thread_local Route *_active;
    friend struct detail::PreparationAllocator;
};

}
