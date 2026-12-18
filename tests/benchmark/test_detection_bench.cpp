// Copyright 2026 Jens A. Koch.
// SPDX-License-Identifier: MIT
// This file is part of jakoch/pinghq.

#include <catch2/benchmark/catch_benchmark.hpp>
#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <memory>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "core/alert/AlertDetector.h"
#include "core/alert/FlapDetector.h"
#include "core/config/Config.h"
#include "core/config/Service.h"
#include "core/storage/Storage.h"

namespace
{

    std::vector<ServiceSnapshot> make_snapshots(int count)
    {
        std::vector<ServiceSnapshot> snapshots;
        snapshots.reserve(static_cast<std::size_t>(count));
        for (int i = 0; i < count; ++i) {
            ServiceSnapshot snapshot;
            snapshot.id              = "bench-" + std::to_string(i);
            snapshot.name            = snapshot.id;
            snapshot.status          = i % 2 == 0 ? ServiceStatus::Up : ServiceStatus::Down;
            snapshot.status_revision = 1;
            snapshots.push_back(std::move(snapshot));
        }
        return snapshots;
    }

} // namespace

TEST_CASE("flap detection over 100 services", "[benchmark]")
{
    FlapDetector detector;
    auto snapshots = make_snapshots(100);
    auto now       = std::chrono::steady_clock::now();
    detector.observe(snapshots, now); // seed

    BENCHMARK("observe 100 flapping services")
    {
        now += std::chrono::seconds(1);
        for (auto& snapshot : snapshots) {
            snapshot.status = snapshot.status == ServiceStatus::Up ? ServiceStatus::Down : ServiceStatus::Up;
            ++snapshot.status_revision;
        }
        return detector.observe(snapshots, now).size();
    };
}

TEST_CASE("alert detection over 100 services", "[benchmark]")
{
    Storage storage;
    std::vector<std::shared_ptr<Service>> services;
    services.reserve(100);
    for (int i = 0; i < 100; ++i) {
        auto service    = std::make_shared<Service>();
        service->id     = "bench-" + std::to_string(i);
        service->name   = service->id;
        service->status = i % 2 == 0 ? ServiceStatus::Up : ServiceStatus::Down;
        services.push_back(std::move(service));
    }
    storage.set_services(services);

    std::unordered_map<std::string, std::string> last_state;
    AlertConfig config;
    detect_transitions(storage, last_state, config); // seed

    BENCHMARK("steady-state scan of 100 services")
    {
        return detect_transitions(storage, last_state, config).size();
    };
}
