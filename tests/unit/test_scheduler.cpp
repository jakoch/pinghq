// Copyright 2026 Jens A. Koch.
// SPDX-License-Identifier: MIT
// This file is part of jakoch/pinghq.

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <atomic>
#include <chrono>
#include <memory>
#include <thread>
#include <vector>

#include "core/config/Config.h"
#include "core/queue/TaskQueue.h"
#include "core/scheduler/Scheduler.h"
#include "core/storage/Storage.h"

TEST_CASE("scheduler enqueues due services on their intervals")
{
    Storage storage;
    auto fast               = std::make_shared<Service>();
    fast->type              = CheckType::Custom;
    fast->target            = "exit 0";
    fast->interval          = 1;
    fast->failure_threshold = 2;
    auto slow               = std::make_shared<Service>();
    slow->type              = CheckType::Custom;
    slow->target            = "exit 0";
    slow->interval          = 5;
    slow->failure_threshold = 2;
    storage.set_services({fast, slow});
    TaskQueue queue(storage);
    queue.start_workers(2);
    Scheduler scheduler;
    scheduler.start(storage.services_view(), queue);

    auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (storage.revision() < 3 && std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    scheduler.stop();
    queue.stop_workers();
    CHECK((storage.revision()) >= (3));
    CHECK(fast->status == ServiceStatus::Up);
    CHECK(slow->status == ServiceStatus::Up);
}

namespace
{

    using Clock = std::chrono::steady_clock;

    // Heap-owned state shared with the stopper thread: even if a stop takes longer
    // than the test's deadline, the detached thread never touches a stack local
    // that has gone out of scope (including the scheduler it stops).
    struct StopRaceState
    {
            std::atomic<bool> go{false};
            std::atomic<bool> done{false};
            std::shared_ptr<Scheduler> scheduler;
    };

    // Repeatedly races start() against stop() at the moment the producer enters
    // its timed wait. A stop that stores the flag without holding the
    // scheduler mutex can notify between the wait's predicate check and waiter
    // registration; the wakeup is lost and join() then blocks for the whole
    // interval (forever when the heap is empty).
    void check_prompt_stop(
        std::shared_ptr<Scheduler>& scheduler, TaskQueue& queue, std::vector<std::shared_ptr<Service>> const & services)
    {
        constexpr int kAttempts = 10000;
        // Time-bounded: 10000 thread races exceed the 120 s test timeout on
        // slow Windows debug runners. A lost wakeup still fails in 1 s.
        auto const overall_deadline = Clock::now() + std::chrono::seconds(30);
        bool all_prompts            = true;

        for (int i = 0; i < kAttempts && all_prompts && Clock::now() < overall_deadline; ++i) {
            auto state       = std::make_shared<StopRaceState>();
            state->scheduler = std::make_shared<Scheduler>();
            scheduler        = state->scheduler;

            std::thread stopper([state] {
                while (!state->go.load(std::memory_order_acquire)) {
                    std::this_thread::yield();
                }
                state->scheduler->stop();
                state->done.store(true, std::memory_order_release);
            });

            state->scheduler->start(services, queue);
            state->go.store(true, std::memory_order_release);

            // One second is generous enough for a loaded CI runner while still
            // catching a genuinely lost wakeup (empty heap = infinite wait).
            auto const deadline = Clock::now() + std::chrono::seconds(1);
            while (!state->done.load(std::memory_order_acquire) && Clock::now() < deadline) {
                std::this_thread::sleep_for(std::chrono::microseconds(20));
            }

            if (state->done.load(std::memory_order_acquire)) {
                stopper.join();
            } else {
                all_prompts = false;
                // The thread keeps its state (and scheduler) alive on its own.
                stopper.detach();
            }
        }

        CHECK(all_prompts);
    }

} // namespace

TEST_CASE("scheduler stop wakes an empty heap promptly")
{
    Storage storage;
    TaskQueue queue(storage);
    std::shared_ptr<Scheduler> scheduler;
    check_prompt_stop(scheduler, queue, {});
}

TEST_CASE("scheduler stop interrupts a long-interval wait")
{
    Storage storage;
    auto svc               = std::make_shared<Service>();
    svc->type              = CheckType::Custom;
    svc->target            = "exit 0";
    svc->interval          = 3600;
    svc->failure_threshold = 2;
    storage.set_services({svc});
    TaskQueue queue(storage);
    std::shared_ptr<Scheduler> scheduler;
    check_prompt_stop(scheduler, queue, storage.services_view());
}
