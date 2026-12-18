// Copyright 2026 Jens A. Koch.
// SPDX-License-Identifier: MIT
// This file is part of jakoch/pinghq.

#include <catch2/benchmark/catch_benchmark.hpp>
#include <catch2/catch_test_macros.hpp>

#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "core/config/Service.h"
#include "core/queue/TaskQueue.h"
#include "core/scheduler/Scheduler.h"
#include "core/storage/Storage.h"

namespace
{

    // Interval 0 keeps every service perpetually due, so the producer pushes
    // as fast as it can: the benchmark measures pure dispatch throughput.
    std::vector<std::shared_ptr<Service>> make_due_services(int count)
    {
        std::vector<std::shared_ptr<Service>> services;
        services.reserve(static_cast<std::size_t>(count));
        for (int i = 0; i < count; ++i) {
            auto service      = std::make_shared<Service>();
            service->id       = "bench-" + std::to_string(i);
            service->name     = service->id;
            service->interval = 0;
            services.push_back(std::move(service));
        }
        return services;
    }

    constexpr int kTasksPerSample = 1000;

} // namespace

TEST_CASE("scheduler dispatch throughput", "[benchmark]")
{
    Storage storage;
    TaskQueue queue(storage);
    auto const services = make_due_services(100);
    Scheduler scheduler;
    // Running across samples so thread setup is not part of the measurement;
    // the queue is drained inside each sample, keeping memory bounded.
    scheduler.start(services, queue);

    BENCHMARK("dispatch 1000 tasks from 100 due services")
    {
        for (int i = 0; i < kTasksPerSample; ++i) {
            auto const task = queue.pop();
            if (!task) {
                break;
            }
        }
        return kTasksPerSample;
    };

    scheduler.stop();
}

TEST_CASE("scheduler start and stop cost", "[benchmark]")
{
    Storage storage;
    auto const services = make_due_services(100);

    BENCHMARK("start + stop with 100 services")
    {
        TaskQueue queue(storage);
        Scheduler scheduler;
        scheduler.start(services, queue);
        scheduler.stop();
        return services.size();
    };
}
