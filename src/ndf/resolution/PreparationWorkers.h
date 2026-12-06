#pragma once

#include <windows.h>
#include <algorithm>
#include <condition_variable>
#include <cstdint>
#include <exception>
#include <functional>
#include <mutex>
#include <span>
#include <thread>
#include <vector>

namespace wrg::ndf {

class PreparationWorkers final {
public:
    static std::uint64_t Budget() {
        constexpr std::uint64_t MAXIMUM_WORKING_BYTES = 256ull * 1024 * 1024;
        constexpr std::uint64_t ADDRESS_SPACE_RESERVE = 512ull * 1024 * 1024;
        MEMORYSTATUSEX memory{};
        memory.dwLength = sizeof(memory);
        return GlobalMemoryStatusEx(&memory) && memory.ullAvailVirtual > ADDRESS_SPACE_RESERVE
            ? (std::min)(MAXIMUM_WORKING_BYTES, memory.ullAvailVirtual - ADDRESS_SPACE_RESERVE)
            : std::uint64_t{0};
    }

    static void Run(std::span<const std::uint64_t> costs, const std::function<void(std::size_t)>& prepare) {
        if (costs.empty()) { return; }
        const auto count = (std::min)({costs.size(), std::size_t{4},
            static_cast<std::size_t>((std::max)(1u, std::thread::hardware_concurrency()))});
        if (count == 1) {
            for (std::size_t index = 0; index < costs.size(); ++index) { prepare(index); }
            return;
        }
        const auto budget = Budget();
        std::mutex mutex;
        std::condition_variable changed;
        std::size_t next = 0, active = 0;
        std::uint64_t reserved = 0;
        bool cancelled = false;
        std::vector<std::exception_ptr> failures(costs.size());
        const auto worker = [&] {
            for (;;) {
                std::size_t index;
                {
                    std::unique_lock lock(mutex);
                    changed.wait(lock, [&] {
                        return cancelled || next == costs.size() || active == 0
                            || (costs[next] <= budget && reserved <= budget - costs[next]);
                    });
                    if (cancelled || next == costs.size()) { return; }
                    index = next++;
                    reserved += costs[index];
                    ++active;
                }
                try { prepare(index); }
                catch (...) { failures[index] = std::current_exception(); }
                {
                    const std::lock_guard lock(mutex);
                    reserved -= costs[index];
                    --active;
                }
                changed.notify_all();
            }
        };
        std::vector<std::jthread> workers;
        workers.reserve(count - 1);
        try {
            for (std::size_t index = 1; index < count; ++index) { workers.emplace_back(worker); }
        } catch (...) {
            {
                const std::lock_guard lock(mutex);
                cancelled = true;
            }
            changed.notify_all();
            throw;
        }
        worker();
        for (auto& thread : workers) { thread.join(); }
        for (const auto& failure : failures) {
            if (failure) { std::rethrow_exception(failure); }
        }
    }
};

}
