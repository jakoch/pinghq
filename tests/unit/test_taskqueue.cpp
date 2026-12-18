// Copyright 2026 Jens A. Koch.
// SPDX-License-Identifier: MIT
// This file is part of jakoch/pinghq.

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <chrono>
#include <memory>
#include <optional>
#include <thread>

#include "core/config/Config.h"
#include "core/queue/TaskQueue.h"
#include "core/storage/Storage.h"

TEST_CASE("pop blocks until a task is pushed and returns nullopt after stop")
{
    Storage storage;
    TaskQueue q(storage);
    std::optional<ServiceCheckTask> got;
    std::thread t([&] {
        got = q.pop();
    });
    auto svc = std::make_shared<Service>();
    svc->id  = "a";
    q.push({svc});
    t.join();
    REQUIRE(got.has_value());
    CHECK((got->service->id) == ("a"));
    q.stop_workers();
    CHECK_FALSE(q.pop().has_value());
}

TEST_CASE("workers execute checks and commit statuses")
{
    Storage storage;
    auto svc               = std::make_shared<Service>();
    svc->type              = CheckType::Custom;
    svc->target            = "exit 0";
    svc->failure_threshold = 2;
    storage.set_services({svc});
    TaskQueue q(storage);
    q.start_workers(2);
    for (int i = 0; i < 4; ++i)
        q.push({svc});
    auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (storage.revision() < 4 && std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    q.stop_workers();
    CHECK((storage.revision()) >= (4));
    CHECK(svc->status == ServiceStatus::Up);
}
