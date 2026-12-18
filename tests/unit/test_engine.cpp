// Copyright 2026 Jens A. Koch.
// SPDX-License-Identifier: MIT
// This file is part of jakoch/pinghq.

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <string>
#include <string_view>
#include <thread>

#include "core/config/Config.h"
#include "core/db/SqliteDb.h"
#include "core/monitor/MonitorEngine.h"

namespace
{

    std::filesystem::path unique_temp_path(std::string_view extension)
    {
        static std::atomic<std::uint64_t> counter{0};
        auto const ticks = std::chrono::steady_clock::now().time_since_epoch().count();
        return std::filesystem::temp_directory_path() / ("pinghq_engine_test_" + std::to_string(ticks) + "_" +
                                                         std::to_string(counter.fetch_add(1)) + std::string(extension));
    }

} // namespace

TEST_CASE("engine runs a bounded config and writes reports")
{
    Config cfg;
    cfg.worker_threads   = 2;
    cfg.max_cycles       = 2;
    cfg.status_json_path = unique_temp_path(".json").string();
    cfg.status_html_path = unique_temp_path(".html").string();
    for (char const * id : {"alpha", "beta"}) {
        auto svc               = std::make_shared<Service>();
        svc->id                = id;
        svc->name              = id;
        svc->type              = CheckType::Custom;
        svc->target            = "exit 0";
        svc->interval          = 1;
        svc->failure_threshold = 2;
        cfg.services.push_back(svc);
    }
    MonitorEngine engine;
    engine.start(cfg);
    CHECK(std::filesystem::exists(cfg.status_json_path));
    CHECK(std::filesystem::exists(cfg.status_html_path));
    std::string json;
    {
        std::ifstream in(cfg.status_json_path);
        json.assign(std::istreambuf_iterator<char>(in), {});
    }
    CHECK(json.find("\"alpha\"") != std::string::npos);
    CHECK(json.find("\"beta\"") != std::string::npos);

    std::error_code ec;
    CHECK(std::filesystem::remove(cfg.status_json_path, ec));
    CHECK(std::filesystem::remove(cfg.status_html_path, ec));
}

TEST_CASE("engine bounded run with no services exits")
{
    Config cfg;
    cfg.worker_threads   = 1;
    cfg.max_cycles       = 2;
    cfg.status_json_path = unique_temp_path(".json").string();
    cfg.status_html_path = unique_temp_path(".html").string();

    // The engine is heap-owned so a broken (non-terminating) run can be
    // stopped from the test thread instead of hanging the suite.
    auto engine = std::make_shared<MonitorEngine>();
    std::atomic<bool> finished{false};
    std::thread runner([engine, &cfg, &finished] {
        engine->start(cfg);
        finished.store(true, std::memory_order_release);
    });

    auto const start    = std::chrono::steady_clock::now();
    auto const deadline = start + std::chrono::seconds(2);
    while (!finished.load(std::memory_order_acquire) && std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    auto const elapsed = std::chrono::steady_clock::now() - start;
    if (!finished.load(std::memory_order_acquire)) {
        engine->stop();
    }
    runner.join();

    CHECK(finished.load(std::memory_order_acquire));
    CHECK(elapsed < std::chrono::seconds(2));
    CHECK(std::filesystem::exists(cfg.status_json_path));
    CHECK(std::filesystem::exists(cfg.status_html_path));

    std::error_code ec;
    CHECK(std::filesystem::remove(cfg.status_json_path, ec));
    CHECK(std::filesystem::remove(cfg.status_html_path, ec));
}

TEST_CASE("engine honors a stop requested before start")
{
    // request_stop() is process-global and intentionally sticky until process
    // exit, so this test must remain the last one that starts an engine.
    MonitorEngine::request_stop();

    Config cfg;
    cfg.worker_threads   = 1;
    cfg.status_json_path = unique_temp_path(".json").string();
    cfg.status_html_path = unique_temp_path(".html").string();
    // No max_cycles: without the pre-start stop this run cannot terminate.

    auto engine = std::make_shared<MonitorEngine>();
    std::atomic<bool> finished{false};
    std::thread runner([engine, &cfg, &finished] {
        engine->start(cfg);
        finished.store(true, std::memory_order_release);
    });

    auto const start    = std::chrono::steady_clock::now();
    auto const deadline = start + std::chrono::seconds(2);
    while (!finished.load(std::memory_order_acquire) && std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    auto const elapsed = std::chrono::steady_clock::now() - start;
    if (!finished.load(std::memory_order_acquire)) {
        engine->stop();
    }
    runner.join();

    CHECK(finished.load(std::memory_order_acquire));
    CHECK(elapsed < std::chrono::seconds(2));
    CHECK(std::filesystem::exists(cfg.status_json_path));
    CHECK(std::filesystem::exists(cfg.status_html_path));

    std::error_code ec;
    CHECK(std::filesystem::remove(cfg.status_json_path, ec));
    CHECK(std::filesystem::remove(cfg.status_html_path, ec));
}

TEST_CASE("engine persists check history with web disabled")
{
    MonitorEngine::clear_stop_request();
    auto dir = unique_temp_path("dir"); // temp dir
    std::filesystem::create_directories(dir);
    Config cfg;
    cfg.data_dir         = dir.string();
    cfg.web.enabled      = false; // works without web
    cfg.worker_threads   = 1;
    cfg.status_json_path = (dir / "status.json").string();
    cfg.status_html_path = (dir / "status.html").string();
    cfg.max_cycles       = 1;
    auto svc             = std::make_shared<Service>();
    svc->id              = "h";
    svc->name            = "H";
    svc->type            = CheckType::Custom;
    svc->target          = "exit 0";
    svc->interval        = 3600;
    cfg.services.push_back(svc);

    MonitorEngine engine;
    engine.start(cfg);

    // separate db file created
    CHECK(std::filesystem::exists(dir / "check_history.db"));
    // not pinghq.db
    SqliteDb reader(dir / "check_history.db");
    auto rows = reader.query("SELECT COUNT(*) FROM check_results WHERE service_id='h' AND success=1", {});
    REQUIRE(rows.size() == 1);
    CHECK((std::stol(rows[0][0])) >= (1)); // every completed check persisted incl success
}
