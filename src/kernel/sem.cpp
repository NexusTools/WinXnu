// SPDX-License-Identifier: GPL-3.0-or-later
#include "kernel/sem.h"

#include "kernel/ipc.h"

#include <chrono>

namespace winxnu::kernel {

SemaphoreRegistry& default_semaphore_registry() {
    static SemaphoreRegistry reg;
    return reg;
}

std::shared_ptr<MachSemaphoreObject> SemaphoreRegistry::find(std::uint64_t id) {
    std::lock_guard<std::mutex> lock(mu_);
    auto it = sems_.find(id);
    if (it == sems_.end()) {
        return nullptr;
    }
    return it->second;
}

std::uint64_t SemaphoreRegistry::create(std::int32_t initial_value) {
    std::lock_guard<std::mutex> lock(mu_);
    const std::uint64_t id = next_id_++;
    auto obj = std::make_shared<MachSemaphoreObject>();
    obj->id = id;
    obj->count = initial_value < 0 ? 0 : initial_value;
    sems_.emplace(id, std::move(obj));
    return id;
}

std::int32_t SemaphoreRegistry::destroy(std::uint64_t id) {
    std::shared_ptr<MachSemaphoreObject> obj;
    {
        std::lock_guard<std::mutex> lock(mu_);
        auto it = sems_.find(id);
        if (it == sems_.end()) {
            return kKernInvalidArgument;
        }
        obj = std::move(it->second);
        sems_.erase(it);
    }
    {
        std::lock_guard<std::mutex> olock(obj->mu);
        obj->destroyed = true;
        ++obj->generation;
    }
    obj->cv.notify_all();
    return kKernSuccess;
}

std::int32_t SemaphoreRegistry::signal(std::uint64_t id) {
    auto obj = find(id);
    if (!obj) {
        return kKernInvalidArgument;
    }
    {
        std::lock_guard<std::mutex> lock(obj->mu);
        if (obj->destroyed) {
            return kKernAborted;
        }
        ++obj->count;
    }
    obj->cv.notify_one();
    return kKernSuccess;
}

std::int32_t SemaphoreRegistry::signal_all(std::uint64_t id) {
    auto obj = find(id);
    if (!obj) {
        return kKernInvalidArgument;
    }
    {
        std::lock_guard<std::mutex> lock(obj->mu);
        if (obj->destroyed) {
            return kKernAborted;
        }
        if (obj->waiters > 0u) {
            obj->count = 0;
            ++obj->generation;
        }
    }
    obj->cv.notify_all();
    return kKernSuccess;
}

std::int32_t SemaphoreRegistry::wait(std::uint64_t id) {
    auto obj = find(id);
    if (!obj) {
        return kKernInvalidArgument;
    }
    std::unique_lock<std::mutex> lock(obj->mu);
    const std::uint64_t start_gen = obj->generation;
    ++obj->waiters;
    while (!obj->destroyed && obj->count == 0 && obj->generation == start_gen) {
        obj->cv.wait(lock);
    }
    --obj->waiters;
    if (obj->destroyed) {
        return kKernAborted;
    }
    if (obj->generation != start_gen) {
        return kKernSuccess;
    }
    --obj->count;
    return kKernSuccess;
}

std::int32_t SemaphoreRegistry::timedwait(std::uint64_t id, std::uint32_t sec, std::uint32_t nsec) {
    auto obj = find(id);
    if (!obj) {
        return kKernInvalidArgument;
    }
    const auto duration = std::chrono::seconds(sec) + std::chrono::nanoseconds(nsec);
    const auto deadline = std::chrono::steady_clock::now() + duration;

    std::unique_lock<std::mutex> lock(obj->mu);
    const std::uint64_t start_gen = obj->generation;
    ++obj->waiters;
    while (!obj->destroyed && obj->count == 0 && obj->generation == start_gen) {
        if (obj->cv.wait_until(lock, deadline) == std::cv_status::timeout) {
            break;
        }
    }
    --obj->waiters;
    if (obj->destroyed) {
        return kKernAborted;
    }
    if (obj->generation != start_gen) {
        return kKernSuccess;
    }
    if (obj->count > 0) {
        --obj->count;
        return kKernSuccess;
    }
    return kKernOperationTimedOut;
}

} // namespace winxnu::kernel
