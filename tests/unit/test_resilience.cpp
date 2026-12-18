// Copyright 2026 Jens A. Koch.
// SPDX-License-Identifier: MIT
// This file is part of jakoch/pinghq.

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

#include "core/check/CheckResult.h"
#include "core/config/Service.h"
#include "core/db/SqliteDb.h"
#include "core/history/CheckHistoryStore.h"
#include "core/incident/IncidentManager.h"
#include "core/storage/Storage.h"
#include "test_util.h"

namespace
{

    std::shared_ptr<Service> make_service(std::string const & id, ServiceStatus status = ServiceStatus::Up)
    {
        auto svc    = std::make_shared<Service>();
        svc->id     = id;
        svc->status = status;
        return svc;
    }

    // Copy every SQLite file of a data directory (database plus sidecars) while
    // the source handles may still be open, i.e. the state a SIGKILL leaves.
    std::vector<std::filesystem::path> copy_data_dir(
        std::filesystem::path const & from, std::filesystem::path const & to)
    {
        std::filesystem::create_directories(to);
        std::vector<std::filesystem::path> copied;
        for (auto const & entry : std::filesystem::directory_iterator(from)) {
            if (!entry.is_regular_file()) {
                continue;
            }
            auto const name = entry.path().filename().string();
            // The two databases plus their sidecars: -journal in the default
            // rollback-journal mode, -wal/-shm when a database runs in WAL mode.
            if (!name.starts_with("pinghq.db") && !name.starts_with("check_history.db")) {
                continue;
            }
            std::filesystem::copy_file(
                entry.path(), to / entry.path().filename(), std::filesystem::copy_options::overwrite_existing);
            copied.push_back(entry.path().filename());
        }
        return copied;
    }

} // namespace

TEST_CASE("reopening a database after an abrupt close keeps the data")
{
    auto const live  = unique_temp_dir();
    auto const crash = unique_temp_dir();

    SqliteDb writer(live / "pinghq.db");
    REQUIRE(writer.open());
    // A tiny page cache plus a large row force the pager to spill the open
    // transaction to disk, so the copy below really captures a hot journal.
    writer.exec("PRAGMA cache_size = 10");
    writer.exec("CREATE TABLE t (id INTEGER PRIMARY KEY, v TEXT NOT NULL)");
    REQUIRE(writer.execute("INSERT INTO t (v) VALUES (?)", {"committed"}));

    // A transaction still open when the process "dies": SQLite's rollback
    // journal on disk holds the pre-transaction pages.
    writer.exec("BEGIN");
    REQUIRE(writer.execute("INSERT INTO t (v) VALUES (?)", {std::string(64 * 1024, 'x')}));

    // Copy the database and its sidecars while the writer is still alive.
    auto const copied = copy_data_dir(live, crash);
    CHECK(std::ranges::find(copied, std::filesystem::path("pinghq.db")) != copied.end());
    CHECK(std::ranges::find(copied, std::filesystem::path("pinghq.db-journal")) != copied.end());

    // Opening the copy runs crash recovery: committed rows survive, the open
    // transaction is rolled back, and the database is not corrupt.
    {
        SqliteDb recovered(crash / "pinghq.db");
        REQUIRE(recovered.open());
        auto const integrity = recovered.query("PRAGMA integrity_check", {});
        REQUIRE(integrity.size() == 1);
        CHECK((integrity[0][0]) == ("ok"));
        auto const rows = recovered.query("SELECT v FROM t ORDER BY id", {});
        REQUIRE(rows.size() == 1);
        CHECK((rows[0][0]) == ("committed"));
    }

    // Reading the copy did not touch the original connection.
    writer.exec("ROLLBACK");
    auto const remaining = writer.query("SELECT COUNT(*) FROM t", {});
    REQUIRE(remaining.size() == 1);
    CHECK((remaining[0][0]) == ("1"));
}

TEST_CASE("a copied data directory restores to the same incidents")
{
    auto const source   = unique_temp_dir();
    auto const restored = unique_temp_dir();

    std::vector<IncidentSnapshot> incidents_before;
    std::vector<HistoryRow> history_before;
    {
        SqliteDb db(source / "pinghq.db");
        Storage storage;
        storage.set_services({make_service("web"), make_service("api")});
        IncidentManager incidents(db, storage);
        incidents.ensure_schema();
        REQUIRE(incidents.create("web", "down", "outage <web>") > 0);
        int const planned = incidents.create("api", "maintenance", "planned work");
        REQUIRE(planned > 0);
        REQUIRE(incidents.append_event("web", "flap_start", "flapping"));
        REQUIRE(incidents.append_event("web", "flap_stop", "stable"));
        REQUIRE(incidents.close(planned));
        incidents_before = incidents.list(false);

        CheckHistoryStore history(source / "check_history.db");
        history.ensure_schema();
        history.append("web", CheckResult{true, 200, 5.0, ""}, ServiceStatus::Up);
        history.append("api", CheckResult{false, 500, 12.5, "boom"}, ServiceStatus::Down);
        history.flush();
        history_before = history.query({});
    }

    auto const copied = copy_data_dir(source, restored);
    CHECK(std::ranges::find(copied, std::filesystem::path("pinghq.db")) != copied.end());
    CHECK(std::ranges::find(copied, std::filesystem::path("check_history.db")) != copied.end());

    {
        SqliteDb db(restored / "pinghq.db");
        Storage storage;
        auto web = make_service("web", ServiceStatus::Unknown);
        auto api = make_service("api", ServiceStatus::Unknown);
        storage.set_services({web, api});
        IncidentManager incidents(db, storage);
        incidents.ensure_schema();

        auto const incidents_after = incidents.list(false);
        REQUIRE(incidents_after.size() == incidents_before.size());
        for (std::size_t i = 0; i < incidents_before.size(); ++i) {
            CHECK((incidents_after[i].id) == (incidents_before[i].id));
            CHECK((incidents_after[i].service_id) == (incidents_before[i].service_id));
            CHECK((incidents_after[i].status) == (incidents_before[i].status));
            CHECK((incidents_after[i].description) == (incidents_before[i].description));
            CHECK((incidents_after[i].opened_at) == (incidents_before[i].opened_at));
            CHECK((incidents_after[i].closed_at) == (incidents_before[i].closed_at));
            REQUIRE(incidents_after[i].events.size() == incidents_before[i].events.size());
            for (std::size_t e = 0; e < incidents_before[i].events.size(); ++e) {
                CHECK((incidents_after[i].events[e].kind) == (incidents_before[i].events[e].kind));
                CHECK((incidents_after[i].events[e].message) == (incidents_before[i].events[e].message));
                CHECK((incidents_after[i].events[e].created_at) == (incidents_before[i].events[e].created_at));
            }
        }

        // The restored open incident is reapplied to the live service on restart;
        // the closed maintenance incident no longer overrides anything.
        incidents.reapply_open_incidents();
        CHECK(web->status == ServiceStatus::Down);
        CHECK(api->status == ServiceStatus::Unknown);

        CheckHistoryStore history(restored / "check_history.db");
        history.ensure_schema();
        auto const history_after = history.query({});
        REQUIRE(history_after.size() == history_before.size());
        for (std::size_t i = 0; i < history_before.size(); ++i) {
            CHECK((history_after[i].service_id) == (history_before[i].service_id));
            CHECK((history_after[i].checked_at) == (history_before[i].checked_at));
            CHECK((history_after[i].success) == (history_before[i].success));
            CHECK((history_after[i].status) == (history_before[i].status));
            CHECK((history_after[i].status_code) == (history_before[i].status_code));
            CHECK((history_after[i].latency_ms) == Catch::Approx(history_before[i].latency_ms));
            CHECK((history_after[i].error_message) == (history_before[i].error_message));
        }
    }
}
