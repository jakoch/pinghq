// Copyright 2026 Jens A. Koch.
// SPDX-License-Identifier: MIT
// This file is part of jakoch/pinghq.

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <atomic>
#include <chrono>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <system_error>
#include <thread>

#include <simdjson.h>

#include "core/config/Config.h"
#include "core/monitor/MonitorEngine.h"
#include "http_client.h"
#include "local_http_server.h"
#include "test_util.h"

namespace
{

    constexpr auto kWaitTimeout = std::chrono::seconds(15);

    int count_occurrences(std::string const & haystack, std::string const & needle)
    {
        int count       = 0;
        std::size_t pos = 0;
        while ((pos = haystack.find(needle, pos)) != std::string::npos) {
            ++count;
            pos += needle.size();
        }
        return count;
    }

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

    Config flap_config(std::filesystem::path const & dir)
    {
        Config cfg;
        cfg.data_dir         = dir.string();
        cfg.worker_threads   = 1;
        cfg.status_json_path = (dir / "status.json").string();
        cfg.status_html_path = (dir / "status.html").string();

        auto svc               = std::make_shared<Service>();
        svc->id                = "engine-flap";
        svc->name              = "Engine Flap";
        svc->type              = CheckType::Custom;
        svc->target            = "exit 0";
        svc->interval          = 3600; // only the flipper drives status changes
        svc->failure_threshold = 2;
        cfg.services.push_back(svc);

        cfg.flap.start_threshold   = 3;
        cfg.flap.window_seconds    = 900;
        cfg.flap.stability_seconds = 1;
        return cfg;
    }

    void flip(std::shared_ptr<Service> const & svc, ServiceStatus status)
    {
        std::lock_guard<std::mutex> lock(svc->mutex);
        svc->status = status;
        ++svc->status_revision;
    }

} // namespace

TEST_CASE("engine emits one flap start and one flap stop")
{
    MonitorEngine::clear_stop_request();
    auto dir = unique_temp_dir();
    LocalHttpServer server;

    auto cfg                   = flap_config(dir);
    cfg.alerts.enabled         = true;
    cfg.alerts.webhook_url     = server.url();
    cfg.alerts.timeout_seconds = 1;
    cfg.alerts.max_retries     = 0;
    cfg.max_cycles             = 30;
    auto svc                   = cfg.services.front();

    MonitorEngine engine;
    std::atomic<bool> finished{false};
    std::thread runner([&] {
        engine.start(cfg);
        finished.store(true, std::memory_order_release);
    });

    REQUIRE(wait_until([&] {
        std::error_code ec;
        return std::filesystem::exists(cfg.status_json_path, ec);
    }));
    // Let the alert detector observe the seeded Up state before flipping.
    std::this_thread::sleep_for(std::chrono::milliseconds(300));

    // revision 1: Down (pre-flap transition alert)
    flip(svc, ServiceStatus::Down);
    std::this_thread::sleep_for(std::chrono::milliseconds(750));
    // revision 2: Up
    flip(svc, ServiceStatus::Up);
    std::this_thread::sleep_for(std::chrono::milliseconds(750));
    // revision 3: Down -> crosses threshold, produces flap_start
    flip(svc, ServiceStatus::Down);
    std::this_thread::sleep_for(std::chrono::milliseconds(750));
    // revisions 4-6: silent while flapping
    flip(svc, ServiceStatus::Up);
    std::this_thread::sleep_for(std::chrono::milliseconds(750));
    flip(svc, ServiceStatus::Down);
    std::this_thread::sleep_for(std::chrono::milliseconds(750));
    flip(svc, ServiceStatus::Up);
    std::this_thread::sleep_for(std::chrono::milliseconds(750));

    auto const received = [&server] {
        std::string text;
        for (auto const & body : server.bodies()) {
            text += body;
        }
        return text;
    };

    bool const got_start = wait_until([&] {
        return received().find("\"kind\": \"flap_start\"") != std::string::npos;
    });

    // stability_seconds = 1: quiet wakes then flap_stop
    bool const got_stop = wait_until([&] {
        return received().find("\"kind\": \"flap_stop\"") != std::string::npos;
    });

    engine.stop();
    if (runner.joinable()) {
        runner.join();
    }

    CHECK(got_start);
    CHECK(got_stop);
    CHECK(finished.load(std::memory_order_acquire));

    auto const bodies   = server.bodies();
    auto const payloads = received();
    CHECK((count_occurrences(payloads, "\"kind\": \"transition\"")) == (2)); // pre-flap down + recovery
    CHECK((count_occurrences(payloads, "\"kind\": \"flap_start\"")) == (1));
    CHECK((count_occurrences(payloads, "\"kind\": \"flap_stop\"")) == (1));
    CHECK((bodies.size()) == (4));

    auto const final_status = read_text(cfg.status_json_path);
    CHECK(final_status.find("\"is_flapping\": false") != std::string::npos);

    // the last delivered payload is valid JSON
    REQUIRE(!bodies.empty());
    auto const payload = bodies.back();
    simdjson::ondemand::parser parser;
    auto padded = simdjson::padded_string(payload);
    auto doc    = parser.iterate(padded);
    (void)doc["kind"].get_string().value();
}

TEST_CASE("engine exposes flapping with alerts disabled")
{
    MonitorEngine::clear_stop_request();
    auto dir = unique_temp_dir();

    auto cfg           = flap_config(dir);
    cfg.alerts.enabled = false;
    cfg.max_cycles     = 1000000;
    cfg.web.enabled    = true;
    cfg.web.bind       = "127.0.0.1";
    cfg.web.port       = 0;
    auto svc           = cfg.services.front();

    MonitorEngine engine;
    std::atomic<bool> finished{false};
    std::thread runner([&] {
        engine.start(cfg);
        finished.store(true, std::memory_order_release);
    });

    REQUIRE(wait_until([&] {
        return engine.web_port() > 0;
    }));
    // let the first observe() seed the detector before flipping
    std::this_thread::sleep_for(std::chrono::milliseconds(300));

    flip(svc, ServiceStatus::Down);
    std::this_thread::sleep_for(std::chrono::milliseconds(750));
    flip(svc, ServiceStatus::Up);
    std::this_thread::sleep_for(std::chrono::milliseconds(750));
    flip(svc, ServiceStatus::Down);
    std::this_thread::sleep_for(std::chrono::milliseconds(750));

    auto const port = engine.web_port();
    std::string last_body;
    bool const exposed = wait_until([&] {
        auto const response = http_get(port, "/api/status");
        if (response.status != 200) {
            return false;
        }
        last_body = response.body;
        return response.body.find("\"is_flapping\": true") != std::string::npos &&
               response.body.find("\"flap_transition_count\": 3") != std::string::npos;
    });

    engine.stop();
    if (runner.joinable()) {
        runner.join();
    }

    CHECK(exposed);
    CHECK(finished.load(std::memory_order_acquire));
}
