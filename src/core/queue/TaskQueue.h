// Copyright 2025-2026 Jens A. Koch.
// SPDX-License-Identifier: MIT
// This file is part of jakoch/pinghq.

#pragma once

#include <atomic>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <optional>
#include <queue>
#include <thread>
#include <vector>

#include "core/config/Service.h"

class CheckHistoryStore;

class Storage;

struct ServiceCheckTask
{
        std::shared_ptr<Service> service;
};

// Thread-safe blocking queue with a fixed pool of check workers.
// Idle workers wait on a condition variable; no polling or busy-waiting.
class TaskQueue
{
    public:
        explicit TaskQueue(Storage& storage);

        void push(ServiceCheckTask task);
        // Blocks until a task is available or stop_workers() has been called,
        // in which case std::nullopt is returned.
        std::optional<ServiceCheckTask> pop();

        void start_workers(int count);
        void stop_workers();

        // Optional per-check history sink; nullptr = no persistence.
        void set_history(CheckHistoryStore* history);

    private:
        void run_worker();

        Storage& storage_;
        std::queue<ServiceCheckTask> queue_;
        std::mutex mutex_;
        std::condition_variable cv_;
        std::atomic<bool> stop_{false};
        std::vector<std::thread> workers_;
        CheckHistoryStore* history_ = nullptr;
};
