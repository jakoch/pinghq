// Copyright 2026 Jens A. Koch.
// SPDX-License-Identifier: MIT
// This file is part of jakoch/pinghq.

#include <catch2/benchmark/catch_benchmark.hpp>
#include <catch2/catch_test_macros.hpp>

#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "core/check/CheckResult.h"
#include "core/config/Service.h"
#include "core/storage/Storage.h"

namespace
{

    std::vector<std::shared_ptr<Service>> make_services(int count)
    {
        std::vector<std::shared_ptr<Service>> services;
        services.reserve(static_cast<std::size_t>(count));
        for (int i = 0; i < count; ++i) {
            auto service      = std::make_shared<Service>();
            service->id       = "bench-" + std::to_string(i);
            service->name     = service->id;
            service->interval = 60;
            services.push_back(std::move(service));
        }
        return services;
    }

} // namespace

TEST_CASE("storage commit and snapshot throughput", "[benchmark]")
{
    Storage storage;
    auto const services = make_services(100);
    storage.set_services(services);
    CheckResult const result{true, 200, 1.5, ""};

    BENCHMARK("commit 100 check results")
    {
        for (auto const & service : services) {
            storage.commit(*service, result);
        }
        return services.size();
    };

    BENCHMARK("snapshot 100 services")
    {
        return storage.snapshot().size();
    };

    BENCHMARK("revision read")
    {
        return storage.revision();
    };
}
