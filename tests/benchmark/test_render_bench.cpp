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
#include "core/status/MetricsRenderer.h"
#include "core/status/StatusRenderer.h"
#include "core/storage/Storage.h"

TEST_CASE("status renderers with 100 services", "[benchmark]")
{
    Storage storage;
    std::vector<std::shared_ptr<Service>> services;
    services.reserve(100);
    for (int i = 0; i < 100; ++i) {
        auto service        = std::make_shared<Service>();
        service->id         = "bench-" + std::to_string(i);
        service->name       = "Service " + std::to_string(i);
        service->target     = "http://127.0.0.1:" + std::to_string(8000 + i) + "/health";
        service->status     = i % 10 == 0 ? ServiceStatus::Down : ServiceStatus::Up;
        service->latency_ms = static_cast<double>(i);
        services.push_back(std::move(service));
    }
    storage.set_services(services);
    StatusRenderer const renderer;

    BENCHMARK("render_json")
    {
        return renderer.render_json(storage).size();
    };

    BENCHMARK("render_html")
    {
        return renderer.render_html(storage).size();
    };

    BENCHMARK("render_metrics")
    {
        return render_metrics(storage).size();
    };
}
