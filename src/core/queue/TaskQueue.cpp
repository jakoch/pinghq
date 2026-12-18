// Copyright 2025-2026 Jens A. Koch.
// SPDX-License-Identifier: MIT
// This file is part of jakoch/pinghq.

#include "TaskQueue.h"

#include <atomic>
#include <mutex>
#include <optional>
#include <string>
#include <utility>

#include "core/check/Checker.h"
#include "core/check/CheckResult.h"
#include "core/config/Service.h"
#include "core/history/CheckHistoryStore.h"
#include "core/storage/Storage.h"

TaskQueue::TaskQueue(Storage& storage) : storage_(storage)
{
}

void TaskQueue::push(ServiceCheckTask task)
{
    {
        std::scoped_lock const lock(mutex_);
        queue_.push(std::move(task));
    }
    cv_.notify_one();
}

std::optional<ServiceCheckTask> TaskQueue::pop()
{
    std::unique_lock<std::mutex> lock(mutex_);
    cv_.wait(lock, [this] {
        return stop_.load(std::memory_order_acquire) || !queue_.empty();
    });
    if (stop_.load(std::memory_order_acquire)) {
        return std::nullopt;
    }
    ServiceCheckTask task = std::move(queue_.front());
    queue_.pop();
    return task;
}

void TaskQueue::start_workers(int count)
{
    for (int i = 0; i < count; ++i) {
        workers_.emplace_back([this] {
            run_worker();
        });
    }
}

void TaskQueue::stop_workers()
{
    stop_.store(true, std::memory_order_release);
    cv_.notify_all();
    for (auto& worker : workers_) {
        if (worker.joinable()) {
            worker.join();
        }
    }
    workers_.clear();
}

void TaskQueue::set_history(CheckHistoryStore* history)
{
    history_ = history;
}

void TaskQueue::run_worker()
{
    while (auto task = pop()) {
        CheckResult const result = run_check(*task->service);
        Service& svc             = *task->service;
        storage_.commit(svc, result);
        if (history_ != nullptr) {
            std::string service_id;
            ServiceStatus status{ServiceStatus::Unknown};
            {
                std::scoped_lock const lock(svc.mutex);
                status     = svc.status;
                service_id = svc.id; // immutable, but copied under lock for safety
            }
            history_->append(service_id, result, status); // no-throw
        }
    }
}
