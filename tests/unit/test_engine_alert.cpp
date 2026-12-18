// Copyright 2026 Jens A. Koch.
// SPDX-License-Identifier: MIT
// This file is part of jakoch/pinghq.

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <system_error>
#include <thread>

#include "core/config/Config.h"
#include "core/monitor/MonitorEngine.h"
#include "local_http_server.h"
#include "test_util.h"

namespace
{

    // Generous enough for ASan builds running the full suite in parallel.
    constexpr auto kWaitTimeout = std::chrono::seconds(15);

    bool wait_until(std::function<bool()> const & predicate)
    {
        auto const deadline = std::chrono::steady_clock::now() + kWaitTimeout;
        while (std::chrono::steady_clock::now() < deadline) {
            if (predicate()) {
                return true;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        return false;
    }

    Config engine_config(std::filesystem::path const & dir, std::string const & webhook_url, bool alerts_enabled)
    {
        Config cfg;
        cfg.data_dir         = dir.string();
        cfg.worker_threads   = 1;
        cfg.max_cycles       = 2;
        cfg.status_json_path = (dir / "status.json").string();
        cfg.status_html_path = (dir / "status.html").string();

        auto svc               = std::make_shared<Service>();
        svc->id                = "engine-alert";
        svc->name              = "Engine Alert";
        svc->type              = CheckType::Custom;
        svc->target            = "exit 0";
        svc->interval          = 1;
        svc->failure_threshold = 2;
        cfg.services.push_back(svc);

        cfg.alerts.enabled         = alerts_enabled;
        cfg.alerts.webhook_url     = webhook_url;
        cfg.alerts.timeout_seconds = 5;
        cfg.alerts.max_retries     = 2;
        cfg.alerts.on_down         = true;
        cfg.alerts.on_recovery     = false; // the check resets Up; only assert the down
        return cfg;
    }

    void join_all(std::thread& runner, std::thread& flipper, MonitorEngine& engine)
    {
        engine.stop();
        if (runner.joinable()) {
            runner.join();
        }
        if (flipper.joinable()) {
            flipper.join();
        }
    }

} // namespace

TEST_CASE("engine with alerts enabled delivers the down alert")
{
    MonitorEngine::clear_stop_request(); // request_stop() is sticky across runs
    auto dir = unique_temp_dir();
    LocalHttpServer server;
    auto cfg = engine_config(dir, server.url(), true);
    // Only one check runs: after it, the manual Down flip below is never
    // overwritten by a later successful check.
    cfg.services.front()->interval = 3600;
    cfg.max_cycles                 = 10;

    MonitorEngine engine;
    std::atomic<bool> finished{false};
    std::thread runner([&] {
        engine.start(cfg);
        finished.store(true, std::memory_order_release);
    });

    // The first report proves the engine completed a wake (and therefore seeded
    // the service as Up) before the status flip below.
    REQUIRE(wait_until([&] {
        std::error_code ec;
        return std::filesystem::exists(cfg.status_json_path, ec);
    }));
    // Let the alert detector observe the seeded Up state before flipping.
    std::this_thread::sleep_for(std::chrono::milliseconds(300));

    std::thread flipper([&] {
        std::lock_guard<std::mutex> lock(cfg.services.front()->mutex);
        cfg.services.front()->status = ServiceStatus::Down;
    });

    bool const delivered = wait_until([&] {
        auto const bodies = server.bodies();
        return std::any_of(bodies.begin(), bodies.end(), [](std::string const & body) {
            return body.find("\"current_state\": \"down\"") != std::string::npos;
        });
    });
    // Give subsequent engine wakes a chance to emit a duplicate if the state
    // tracking is broken.
    std::this_thread::sleep_for(std::chrono::milliseconds(400));
    join_all(runner, flipper, engine);

    CHECK(finished.load(std::memory_order_acquire));
    CHECK(delivered);
    auto const bodies = server.bodies();
    REQUIRE((bodies.size()) == (1));
    CHECK(bodies.front().find("\"service_id\": \"engine-alert\"") != std::string::npos);
    CHECK(bodies.front().find("\"previous_state\": \"up\"") != std::string::npos);
    CHECK(bodies.front().find("\"current_state\": \"down\"") != std::string::npos);
}

TEST_CASE("engine with alerts disabled never posts the webhook")
{
    MonitorEngine::clear_stop_request();
    auto dir = unique_temp_dir();
    LocalHttpServer server;
    auto const cfg = engine_config(dir, server.url(), false);

    MonitorEngine engine;
    std::atomic<bool> finished{false};
    std::thread runner([&] {
        engine.start(cfg);
        finished.store(true, std::memory_order_release);
    });
    bool const completed = wait_until([&] {
        return finished.load(std::memory_order_acquire);
    });
    std::thread flipper([] { });
    join_all(runner, flipper, engine);

    CHECK(completed);
    CHECK(server.bodies().empty());
}
