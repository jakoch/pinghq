// Copyright 2025-2026 Jens A. Koch.
// SPDX-License-Identifier: MIT
// This file is part of jakoch/pinghq.

#include "Scheduler.h"

#include <atomic>
#include <chrono>
#include <memory>
#include <mutex>
#include <utility>
#include <vector>

#include "core/config/Service.h"
#include "core/queue/TaskQueue.h"

namespace
{

    using Clock = std::chrono::steady_clock;

} // namespace

Scheduler::Scheduler() = default;

Scheduler::~Scheduler()
{
    stop();
}

void Scheduler::start(std::vector<std::shared_ptr<Service>> const & services, TaskQueue& queue)
{
    stop(); // join a previous run before (re)starting

    {
        std::scoped_lock const lock(mutex_);
        stop_.store(false, std::memory_order_release);
        queue_ = &queue;
        while (!heap_.empty()) {
            heap_.pop();
        }
        auto const now = Clock::now();
        for (auto const & svc : services) {
            if (svc) {
                heap_.push(DueEntry{.due = now, .service = svc.get(), .owner = svc}); // all services are due at startup
            }
        }
    }

    thread_ = std::thread([this] {
        run();
    });
}

void Scheduler::stop()
{
    {
        // Set the flag while holding the mutex the producer holds when it
        // evaluates the wait predicate. This closes the window between the
        // predicate check and the condition variable registering the waiter:
        // either the producer sees the flag, or it is already a waiter and
        // the notification below wakes it.
        std::scoped_lock const lock(mutex_);
        stop_.store(true, std::memory_order_release);
    }
    cv_.notify_all();
    if (thread_.joinable()) {
        thread_.join();
    }
}

void Scheduler::run()
{
    std::unique_lock<std::mutex> lock(mutex_);
    while (!stop_.load(std::memory_order_acquire)) {
        if (heap_.empty()) {
            // No services configured: sleep until stop() rather than spinning.
            cv_.wait(lock, [this] {
                return stop_.load(std::memory_order_acquire);
            });
            break;
        }

        DueEntry next = heap_.top();
        heap_.pop();

        cv_.wait_until(lock, next.due, [this] {
            return stop_.load(std::memory_order_acquire);
        });
        if (stop_.load(std::memory_order_acquire)) {
            break;
        }

        lock.unlock();
        queue_->push(ServiceCheckTask{next.owner});
        lock.lock();

        if (stop_.load(std::memory_order_acquire)) {
            break;
        }
        heap_.push(
            DueEntry{
                .due     = next.due + std::chrono::seconds(next.service->interval),
                .service = next.service,
                .owner   = std::move(next.owner)});
    }
}
