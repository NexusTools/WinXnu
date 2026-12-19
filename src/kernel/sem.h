// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <condition_variable>
#include <cstdint>
#include <memory>
#include <mutex>
#include <unordered_map>

namespace winxnu::kernel {

struct MachSemaphoreObject {
    std::uint64_t id = 0;
    std::int32_t count = 0;
    std::uint32_t waiters = 0;
    std::uint64_t generation = 0;
    bool destroyed = false;
    std::mutex mu;
    std::condition_variable cv;
};

class SemaphoreRegistry {
public:
    SemaphoreRegistry() = default;
    ~SemaphoreRegistry() = default;

    std::uint64_t create(std::int32_t initial_value);
    std::int32_t destroy(std::uint64_t id);
    std::int32_t signal(std::uint64_t id);
    std::int32_t signal_all(std::uint64_t id);
    std::int32_t wait(std::uint64_t id);
    std::int32_t timedwait(std::uint64_t id, std::uint32_t sec, std::uint32_t nsec);

private:
    std::shared_ptr<MachSemaphoreObject> find(std::uint64_t id);

    std::mutex mu_;
    std::uint64_t next_id_ = 1;
    std::unordered_map<std::uint64_t, std::shared_ptr<MachSemaphoreObject>> sems_;
};

// Global process-local default registry used by Mach traps & MIG.
SemaphoreRegistry& default_semaphore_registry();

} // namespace winxnu::kernel
