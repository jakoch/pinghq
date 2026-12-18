// Copyright 2026 Jens A. Koch.
// SPDX-License-Identifier: MIT
// This file is part of jakoch/pinghq.

#include <catch2/benchmark/catch_benchmark.hpp>
#include <catch2/catch_test_macros.hpp>

#include <memory>
#include <thread>
#include <vector>

#include "core/config/Service.h"
#include "core/queue/TaskQueue.h"
#include "core/storage/Storage.h"

TEST_CASE("task queue roundtrip", "[benchmark]")
{
    Storage storage;
    TaskQueue queue(storage);
    auto const service = std::make_shared<Service>();

    BENCHMARK("push + pop one task")
    {
        queue.push(ServiceCheckTask{service});
        auto const task = queue.pop();
        return task.has_value();
    };
}

TEST_CASE("task queue contended producers", "[benchmark]")
{
    Storage storage;
    TaskQueue queue(storage);
    auto const service         = std::make_shared<Service>();
    constexpr int kProducers   = 4;
    constexpr int kPerProducer = 250;

    BENCHMARK("drain 1000 tasks from 4 producer threads")
    {
        std::vector<std::thread> producers;
        producers.reserve(kProducers);
        for (int p = 0; p < kProducers; ++p) {
            producers.emplace_back([&queue, service] {
                for (int i = 0; i < kPerProducer; ++i) {
                    queue.push(ServiceCheckTask{service});
                }
            });
        }
        for (int i = 0; i < kProducers * kPerProducer; ++i) {
            (void)queue.pop();
        }
        for (auto& producer : producers) {
            producer.join();
        }
        return kProducers * kPerProducer;
    };
}
