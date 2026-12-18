// Copyright 2026 Jens A. Koch.
// SPDX-License-Identifier: MIT
// This file is part of jakoch/pinghq.

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <chrono>
#include <cstdint>
#include <memory>
#include <string>
#include <thread>

#include "core/config/Config.h"
#include "core/monitor/MonitorEngine.h"
#include "http_client.h"
#include "test_util.h"

TEST_CASE("web disabled by default")
{
    auto dir = unique_temp_dir();
    Config cfg;
    cfg.max_cycles = 1;
    cfg.data_dir   = dir.string();
    MonitorEngine engine;
    CHECK((engine.web_port()) == (0));
    engine.start(cfg); // no server should be bound
    CHECK((engine.web_port()) == (0));
}

TEST_CASE("engine serves API with web enabled")
{
    auto dir = unique_temp_dir();
    MonitorEngine::clear_stop_request(); // request_stop() is sticky across runs
    Config cfg;
    cfg.max_cycles         = 1;
    cfg.web.enabled        = true;
    cfg.web.bind           = "127.0.0.1";
    cfg.web.port           = 0;
    cfg.data_dir           = dir.string();
    auto svc               = std::make_shared<Service>();
    svc->id                = "engine-web";
    svc->name              = "Engine Web";
    svc->type              = CheckType::Custom;
    svc->target            = "exit 0";
    svc->interval          = 60;
    svc->failure_threshold = 2;
    cfg.services.push_back(svc);

    MonitorEngine engine;
    CHECK((engine.web_port()) == (0)); // no port published before start
    std::thread runner([&] {
        engine.start(cfg);
    });
    uint16_t port = 0;
    auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (port == 0 && std::chrono::steady_clock::now() < deadline) {
        port = engine.web_port();
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    REQUIRE(port > 0);
    auto r = http_get(port, "/api/status");
    CHECK((r.status) == (200));
    CHECK(r.body.find("engine-web") != std::string::npos);
    runner.join();
    CHECK((engine.web_port()) == (0)); // server stopped
}
