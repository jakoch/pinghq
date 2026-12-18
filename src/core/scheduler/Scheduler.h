// Copyright 2025-2026 Jens A. Koch.
// SPDX-License-Identifier: MIT
// This file is part of jakoch/pinghq.

#pragma once

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <queue>
#include <thread>
#include <vector>

#include "core/config/Service.h"

class TaskQueue;

// Feeds due services into a TaskQueue from a single producer thread.
// Idle time is spent in a timed condition-variable wait, so no CPU is burned
// between checks and stop() wakes the producer immediately.
class Scheduler
{
    public:
        Scheduler();
        ~Scheduler();

        Scheduler(Scheduler const &)            = delete;
        Scheduler& operator=(Scheduler const &) = delete;

        void start(std::vector<std::shared_ptr<Service>> const & services, TaskQueue& queue);
        void stop();

    private:
        struct DueEntry
        {
                std::chrono::steady_clock::time_point due;
                Service* service;
                std::shared_ptr<Service> owner; // keeps the service alive and supplies tasks
        };

        struct DueEntryCompare
        {
                bool operator()(DueEntry const & lhs, DueEntry const & rhs) const
                {
                    return lhs.due > rhs.due; // earliest due time on top
                }
        };

        void run();

        std::atomic<bool> stop_{false};
        std::mutex mutex_;
        std::condition_variable cv_;
        std::priority_queue<DueEntry, std::vector<DueEntry>, DueEntryCompare> heap_;
        TaskQueue* queue_ = nullptr;
        std::thread thread_;
};
