// Copyright 2026 Jens A. Koch.
// SPDX-License-Identifier: MIT
// This file is part of jakoch/pinghq.

#include <catch2/benchmark/catch_benchmark.hpp>
#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <filesystem>
#include <string>

#include "core/check/CheckResult.h"
#include "core/config/Service.h"
#include "core/history/CheckHistoryStore.h"

TEST_CASE("check history append and query", "[benchmark]")
{
    auto const dir =
        std::filesystem::temp_directory_path() /
        ("pinghq_bench_history_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    std::filesystem::create_directories(dir);
    CheckHistoryStore store(dir / "check_history.db");
    store.ensure_schema();
    CheckResult const result{true, 200, 2.5, ""};

    // What a worker pays: enqueue only.
    BENCHMARK("append one check result (enqueue)")
    {
        store.append("bench", result, ServiceStatus::Up);
        return 1;
    };
    // Not measured: keep rows from piling into the next case (and never let the
    // bounded buffer turn the enqueue measurement into a blocking one).
    store.flush();

    // End-to-end: enqueue one row and wait for the commit.
    BENCHMARK("append one check result (enqueue + flush)")
    {
        store.append("bench", result, ServiceStatus::Up);
        store.flush();
        return 1;
    };

    // Production shape: many checks between commits, one flush.
    BENCHMARK("append 100 checks + flush")
    {
        for (int i = 0; i < 100; ++i) {
            store.append("bench", result, ServiceStatus::Up);
        }
        store.flush();
        return 100;
    };

    // The append benchmark above has accumulated rows by now.
    BENCHMARK("query 100 newest rows")
    {
        HistoryQuery filter;
        filter.limit = 100;
        return store.query(filter).size();
    };

    BENCHMARK("query 100 newest rows for one service")
    {
        HistoryQuery filter;
        filter.service_id = "bench";
        filter.limit      = 100;
        return store.query(filter).size();
    };

    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
}
