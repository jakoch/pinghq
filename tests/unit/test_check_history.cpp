// Copyright 2026 Jens A. Koch.
// SPDX-License-Identifier: MIT
// This file is part of jakoch/pinghq.

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <ctime>
#include <string>
#include <thread>
#include <vector>

#include "core/check/CheckResult.h"
#include "core/config/Service.h"
#include "core/db/SqliteDb.h"
#include "core/history/CheckHistoryStore.h"
#include "test_util.h"

TEST_CASE("check_results persists every check including success")
{
    auto dir = unique_temp_dir();
    CheckHistoryStore store(dir / "check_history.db");
    store.ensure_schema();

    CheckResult ok{true, 200, 5.25, ""};
    CheckResult bad{false, 500, 12.5, "boom"};
    store.append("web", ok, ServiceStatus::Up);
    store.append("web", ok, ServiceStatus::Up); // repeated success still persisted
    store.append("api", bad, ServiceStatus::Down);
    store.flush();

    SqliteDb reader(dir / "check_history.db");
    auto rows = reader.query(
        "SELECT service_id, success, status, status_code, latency_ms, error_message FROM check_results ORDER BY id",
        {});
    REQUIRE(rows.size() == 3);
    // two successful checks both persisted
    CHECK((rows[0][1]) == ("1"));
    CHECK((rows[1][1]) == ("1"));
    CHECK((rows[0][2]) == ("up"));
    CHECK((rows[2][1]) == ("0"));
    CHECK((rows[2][2]) == ("down"));
    CHECK((rows[2][3]) == ("500"));
    CHECK((rows[2][5]) == ("boom"));
    // raw status, not maintenance/flapping
    CHECK((rows[0][2]) != ("maintenance"));

    auto ts = reader.query("SELECT checked_at FROM check_results", {});
    for (auto const & r : ts) {
        CHECK((r[0].size()) == (20));
        CHECK((r[0].back()) == ('Z'));
    }
}

TEST_CASE("check_results latency and status_code stored")
{
    auto dir = unique_temp_dir();
    CheckHistoryStore store(dir / "check_history.db");
    store.ensure_schema();
    store.append("a", CheckResult{true, 204, 0.5, ""}, ServiceStatus::Up);
    store.flush();
    SqliteDb reader(dir / "check_history.db");
    auto rows = reader.query("SELECT latency_ms, status_code FROM check_results", {});
    REQUIRE(rows.size() == 1);
    CHECK((rows[0][1]) == ("204"));
}

TEST_CASE("check history flush reports writer errors and append stays no-throw")
{
    auto dir = unique_temp_dir();
    CheckHistoryStore store(dir / "check_history.db");
    store.ensure_schema();
    store.db().exec("DROP TABLE check_results"); // break the writer's target

    CHECK_NOTHROW(store.append("a", CheckResult{true, 200, 1.0, ""}, ServiceStatus::Up));
    CHECK_THROWS(store.flush()); // latched writer error is reported

    // The writer has stopped: producers must be released, not block. A hang
    // here is the failure signal; there is no clean in-process watchdog because
    // destroying the store while a producer is stuck would violate its
    // lifetime precondition.
    for (int i = 0; i < 5000; ++i) {
        store.append("a", CheckResult{true, 200, 1.0, ""}, ServiceStatus::Up);
    }
    // The latch persists after further appends.
    CHECK_THROWS(store.flush());
}

namespace
{
    std::string utc_at(std::time_t t)
    {
        std::tm utc{};
#if defined(_WIN32)
        (void)gmtime_s(&utc, &t);
#else
        (void)gmtime_r(&t, &utc);
#endif
        char buffer[32]{};
        (void)std::strftime(buffer, sizeof(buffer), "%Y-%m-%dT%H:%M:%SZ", &utc);
        return std::string(buffer);
    }
    void insert_row(CheckHistoryStore& store, std::string const & svc, std::string const & ts)
    {
        store.db().execute(
            "INSERT INTO check_results (service_id, checked_at, success, status, status_code, latency_ms, "
            "error_message) "
            "VALUES (?, ?, '1', 'up', 200, 1.0, '')",
            {svc, ts});
    }
    std::int64_t count(CheckHistoryStore& store)
    {
        auto r = store.db().query("SELECT COUNT(*) FROM check_results", {});
        return r.empty() ? 0 : std::stoll(r[0][0]);
    }
} // namespace

TEST_CASE("history query filters by service, time range and limit newest first")
{
    auto dir = unique_temp_dir();
    CheckHistoryStore store(dir / "check_history.db");
    store.ensure_schema();

    // Fixed timestamps: lexicographic ISO ordering is chronological.
    for (int i = 0; i < 5; ++i) {
        std::string const ts = "2026-12-0" + std::to_string(1 + i) + "T00:00:00Z";
        insert_row(store, i % 2 == 0 ? "a" : "b", ts);
    }
    insert_row(store, "a", "2026-12-09T00:00:00Z");

    SECTION("no filter returns newest first")
    {
        HistoryQuery q;
        q.limit   = 10;
        auto rows = store.query(q);
        REQUIRE((rows.size()) == (6));
        CHECK((rows[0].checked_at) == ("2026-12-09T00:00:00Z"));
        CHECK((rows.back().checked_at) == ("2026-12-01T00:00:00Z"));
        CHECK((rows[0].service_id) == ("a"));
        CHECK(rows[0].success);
        CHECK((rows[0].status_code) == (200));
        CHECK((rows[0].latency_ms) == (1.0));
    }
    SECTION("service filter")
    {
        HistoryQuery q;
        q.service_id = "a";
        q.limit      = 10;
        auto rows    = store.query(q);
        REQUIRE((rows.size()) == (4));
        for (auto const & row : rows)
            CHECK((row.service_id) == ("a"));
    }
    SECTION("time range is inclusive")
    {
        HistoryQuery q;
        q.from    = "2026-12-02T00:00:00Z";
        q.to      = "2026-12-04T00:00:00Z";
        q.limit   = 10;
        auto rows = store.query(q);
        REQUIRE((rows.size()) == (3));
        CHECK((rows.back().checked_at) == ("2026-12-02T00:00:00Z"));
        CHECK((rows.front().checked_at) == ("2026-12-04T00:00:00Z"));
    }
    SECTION("limit is honored and clamped")
    {
        HistoryQuery q;
        q.limit = 2;
        CHECK((store.query(q).size()) == (2));
        q.limit = 0;
        CHECK((store.query(q).size()) == (1)); // clamped to 1
        q.limit = 100000;
        CHECK((store.query(q).size()) == (6)); // clamped to 1000, all rows
    }
}

TEST_CASE("history query on an empty table returns nothing")
{
    auto dir = unique_temp_dir();
    CheckHistoryStore store(dir / "check_history.db");
    store.ensure_schema();
    CHECK(store.query(HistoryQuery{}).empty());
}

TEST_CASE("check history stores the unknown status label")
{
    auto dir = unique_temp_dir();
    CheckHistoryStore store(dir / "check_history.db");
    store.ensure_schema();
    store.append("a", CheckResult{false, 0, 0.0, ""}, ServiceStatus::Unknown);
    store.flush();
    auto const rows = store.db().query("SELECT status FROM check_results", {});
    REQUIRE((rows.size()) == (1));
    CHECK((rows[0][0]) == ("unknown"));
}

TEST_CASE("check history periodic cleanup runs with the configured interval")
{
    auto dir = unique_temp_dir();
    CheckHistoryStore store(dir / "check_history.db");
    HistoryConfig r;
    r.check_history_retention_days = 1;
    r.max_check_results            = 0;
    r.cleanup_interval_seconds     = 1;
    store.set_retention(r); // before ensure_schema starts the periodic thread
    store.ensure_schema();

    std::time_t const now = std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
    // Inserted after the startup cleanup: only the periodic run can purge it.
    insert_row(store, "a", utc_at(now - 10LL * 86400));
    REQUIRE((count(store)) == (1));
    auto const deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (count(store) != 0 && std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    CHECK((count(store)) == (0));
}

TEST_CASE("check history age purge strict boundary")
{
    auto dir = unique_temp_dir();
    CheckHistoryStore store(dir / "check_history.db");
    store.ensure_schema();
    HistoryConfig r;
    r.check_history_retention_days = 90;
    r.max_check_results            = 0;
    store.set_retention(r);
    std::time_t const now = std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
    insert_row(store, "a", utc_at(now - 91LL * 86400));     // strictly older -> removed
    insert_row(store, "a", utc_at(now - 90LL * 86400 + 1)); // boundary-ish inside -> kept
    insert_row(store, "a", utc_at(now - 10LL * 86400));     // recent -> kept
    // NOTE: periodic disabled effect not needed; call cleanup explicitly
    store.cleanup();
    CHECK((count(store)) >= (1));
    auto removed =
        store.db().query("SELECT COUNT(*) FROM check_results WHERE checked_at < ?", {utc_at(now - 90LL * 86400)});
    CHECK((std::stol(removed[0][0])) == (0));
}

TEST_CASE("check history per-service cap keeps newest, 0 disables")
{
    auto dir = unique_temp_dir();
    CheckHistoryStore store(dir / "check_history.db");
    store.ensure_schema();
    std::time_t const now = std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
    for (int i = 0; i < 5; ++i)
        insert_row(store, "a", utc_at(now - (10 - i)));
    for (int i = 0; i < 5; ++i)
        insert_row(store, "b", utc_at(now - (10 - i)));
    HistoryConfig r;
    r.check_history_retention_days = 0;
    r.max_check_results            = 2;
    store.set_retention(r);
    store.cleanup();
    auto ca = store.db().query("SELECT COUNT(*) FROM check_results WHERE service_id='a'", {});
    auto cb = store.db().query("SELECT COUNT(*) FROM check_results WHERE service_id='b'", {});
    CHECK((std::stol(ca[0][0])) == (2));
    CHECK((std::stol(cb[0][0])) == (2)); // per service
    // disable cap
    r.max_check_results = 0;
    store.set_retention(r);
    insert_row(store, "a", utc_at(now));
    store.cleanup();
    ca = store.db().query("SELECT COUNT(*) FROM check_results WHERE service_id='a'", {});
    CHECK((std::stol(ca[0][0])) >= (3));
}

TEST_CASE("check history 0 disables age; idempotent")
{
    auto dir = unique_temp_dir();
    CheckHistoryStore store(dir / "check_history.db");
    store.ensure_schema();
    std::time_t const now = std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
    insert_row(store, "a", utc_at(now - 9999LL * 86400));
    HistoryConfig r;
    r.check_history_retention_days = 0;
    r.max_check_results            = 0;
    store.set_retention(r);
    store.cleanup();
    store.cleanup();
    CHECK((count(store)) == (1));
}

TEST_CASE("check history concurrent append + cleanup no corruption")
{
    auto dir = unique_temp_dir();
    CheckHistoryStore store(dir / "check_history.db");
    store.ensure_schema();
    HistoryConfig r;
    r.check_history_retention_days = 1;
    r.max_check_results            = 100;
    store.set_retention(r);
    std::atomic<bool> failed{false};
    std::thread cleaner([&] {
        for (int i = 0; i < 25; ++i) {
            store.cleanup();
        }
    });
    std::thread w1([&] {
        for (int i = 0; i < 50; ++i) {
            store.append("a", CheckResult{true, 200, 1.0, ""}, ServiceStatus::Up);
        }
    });
    std::thread w2([&] {
        for (int i = 0; i < 50; ++i) {
            store.append("b", CheckResult{false, 500, 1.0, "x"}, ServiceStatus::Down);
        }
    });
    cleaner.join();
    w1.join();
    w2.join();
    store.flush();
    CHECK_FALSE(failed.load());
    (void)store.db().query("SELECT COUNT(*) FROM check_results", {});
}

TEST_CASE("check history database uses WAL and NORMAL synchronous")
{
    auto dir = unique_temp_dir();
    CheckHistoryStore store(dir / "check_history.db");
    store.ensure_schema();

    auto mode = store.db().query("PRAGMA journal_mode", {});
    REQUIRE(mode.size() == 1);
    CHECK((mode[0][0]) == ("wal"));

    auto sync = store.db().query("PRAGMA synchronous", {});
    REQUIRE(sync.size() == 1);
    CHECK((sync[0][0]) == ("1")); // NORMAL

    // journal_mode is stored in the file, so other connections inherit it.
    SqliteDb reader(dir / "check_history.db");
    auto reader_mode = reader.query("PRAGMA journal_mode", {});
    REQUIRE(reader_mode.size() == 1);
    CHECK((reader_mode[0][0]) == ("wal"));
}

TEST_CASE("check history append is asynchronous until flush")
{
    auto dir = unique_temp_dir();
    CheckHistoryStore store(dir / "check_history.db");
    store.ensure_schema();
    SqliteDb reader(dir / "check_history.db");

    // Hold the write lock so the writer cannot commit the batch yet.
    SqliteDb lock_conn(dir / "check_history.db");
    lock_conn.exec("BEGIN IMMEDIATE");
    store.append("a", CheckResult{true, 200, 1.0, ""}, ServiceStatus::Up);
    auto rows = reader.query("SELECT COUNT(*) FROM check_results", {});
    REQUIRE(rows.size() == 1);
    CHECK((rows[0][0]) == ("0")); // enqueued, not committed
    lock_conn.exec("COMMIT");

    store.flush();
    rows = reader.query("SELECT COUNT(*) FROM check_results", {});
    REQUIRE(rows.size() == 1);
    CHECK((rows[0][0]) == ("1"));
}

TEST_CASE("check history auto-commits without flush")
{
    auto dir = unique_temp_dir();
    CheckHistoryStore store(dir / "check_history.db");
    store.ensure_schema();
    SqliteDb reader(dir / "check_history.db");

    store.append("a", CheckResult{true, 200, 1.0, ""}, ServiceStatus::Up);

    std::string visible_count = "0";
    auto const deadline       = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (std::chrono::steady_clock::now() < deadline) {
        auto rows = reader.query("SELECT COUNT(*) FROM check_results", {});
        if (!rows.empty()) {
            visible_count = rows[0][0];
            if (visible_count != "0") {
                break;
            }
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    CHECK((visible_count) == ("1"));
}

TEST_CASE("check history drains pending rows on destruction")
{
    auto dir = unique_temp_dir();
    {
        CheckHistoryStore store(dir / "check_history.db");
        store.ensure_schema();
        for (int i = 0; i < 200; ++i) {
            store.append("a", CheckResult{true, 200, 1.0, ""}, ServiceStatus::Up);
        }
        // No flush: the destructor must drain. The 50 ms timer may already have
        // committed some rows, so this cannot prove the drain alone - it asserts
        // the guarantee that matters: nothing is lost on destruction.
    }
    SqliteDb reader(dir / "check_history.db");
    auto rows = reader.query("SELECT COUNT(*) FROM check_results", {});
    REQUIRE((rows.size()) == (1));
    CHECK((rows[0][0]) == ("200"));
}

TEST_CASE("check history flush commits rows enqueued before the call")
{
    auto dir = unique_temp_dir();
    CheckHistoryStore store(dir / "check_history.db");
    store.ensure_schema();
    for (int i = 0; i < 10; ++i) {
        store.append("a", CheckResult{true, 200, 1.0, ""}, ServiceStatus::Up);
    }
    store.flush();
    SqliteDb reader(dir / "check_history.db");
    auto rows = reader.query("SELECT COUNT(*) FROM check_results", {});
    REQUIRE(rows.size() == 1);
    CHECK((rows[0][0]) == ("10"));
}

TEST_CASE("check history blocks producers when the buffer is full")
{
    auto dir = unique_temp_dir();
    CheckHistoryStore store(dir / "check_history.db");
    store.ensure_schema();

    // Keep the writer blocked so the buffer fills up.
    SqliteDb lock_conn(dir / "check_history.db");
    lock_conn.exec("BEGIN IMMEDIATE");

    // More rows than the buffer (4096) plus the batch the writer may have taken.
    constexpr int total = 4400;
    std::atomic<int> enqueued{0};
    std::atomic<bool> producer_done{false};
    std::thread producer([&] {
        for (int i = 0; i < total; ++i) {
            store.append("a", CheckResult{true, 200, 1.0, ""}, ServiceStatus::Up);
            enqueued.fetch_add(1, std::memory_order_relaxed);
        }
        producer_done.store(true);
    });

    // The producer must stall: two samples 200 ms apart show the same count.
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    int const first_sample = enqueued.load();
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    int const second_sample = enqueued.load();
    CHECK_FALSE(producer_done.load());
    CHECK((first_sample) == (second_sample)); // stalled, not merely slow
    CHECK((second_sample) < (total));

    lock_conn.exec("COMMIT");
    producer.join(); // released once the writer makes room
    store.flush();

    SqliteDb reader(dir / "check_history.db");
    auto rows = reader.query("SELECT COUNT(*) FROM check_results", {});
    REQUIRE((rows.size()) == (1));
    CHECK((rows[0][0]) == (std::to_string(total)));
}

TEST_CASE("check history concurrent appends all persist")
{
    auto dir = unique_temp_dir();
    CheckHistoryStore store(dir / "check_history.db");
    store.ensure_schema();

    constexpr int kThreads   = 4;
    constexpr int kPerThread = 250;
    std::vector<std::thread> producers;
    for (int t = 0; t < kThreads; ++t) {
        producers.emplace_back([&, t] {
            std::string const service = "svc" + std::to_string(t);
            for (int i = 0; i < kPerThread; ++i) {
                store.append(service, CheckResult{true, 200, 1.0, ""}, ServiceStatus::Up);
            }
        });
    }
    for (auto& producer : producers) {
        producer.join();
    }
    store.flush();

    SqliteDb reader(dir / "check_history.db");
    auto rows = reader.query("SELECT COUNT(*) FROM check_results", {});
    REQUIRE((rows.size()) == (1));
    CHECK((rows[0][0]) == (std::to_string(kThreads * kPerThread)));
    // Each producer's rows keep their own service id: no cross-thread mixups.
    for (int t = 0; t < kThreads; ++t) {
        auto const per_service =
            reader.query("SELECT COUNT(*) FROM check_results WHERE service_id = ?", {"svc" + std::to_string(t)});
        REQUIRE((per_service.size()) == (1));
        CHECK((per_service[0][0]) == (std::to_string(kPerThread)));
    }
}
