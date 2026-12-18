// Copyright 2026 Jens A. Koch.
// SPDX-License-Identifier: MIT
// This file is part of jakoch/pinghq.

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <cstdint>
#include <ctime>
#include <filesystem>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "core/analytics/Analytics.h"
#include "core/config/Config.h"
#include "core/db/SqliteDb.h"
#include "core/storage/Storage.h"
#include "core/web/WebServer.h"
#include "http_client.h"
#include "test_util.h"

namespace
{

    void create_incident_schema(SqliteDb& db)
    {
        db.exec(
            "CREATE TABLE incidents (id INTEGER PRIMARY KEY AUTOINCREMENT, service_id TEXT NOT NULL, "
            "status TEXT NOT NULL, description TEXT NOT NULL DEFAULT '', opened_at TEXT NOT NULL, closed_at TEXT)");
    }

    void create_history_schema(SqliteDb& db)
    {
        db.exec(
            "CREATE TABLE check_results (id INTEGER PRIMARY KEY AUTOINCREMENT, service_id TEXT NOT NULL, "
            "checked_at TEXT NOT NULL, success INTEGER NOT NULL, status TEXT NOT NULL, status_code INTEGER NOT NULL, "
            "latency_ms REAL NOT NULL, error_message TEXT NOT NULL DEFAULT '')");
    }

    void insert_incident(
        SqliteDb& db, std::string const & service, std::string const & opened, std::string const & closed)
    {
        REQUIRE(db.execute(
            "INSERT INTO incidents (service_id, status, description, opened_at, closed_at) VALUES (?, 'down', '', ?, "
            "?)",
            {service, opened, closed}));
    }

    void insert_check(SqliteDb& db, std::string const & service, std::string const & at, bool success, double latency)
    {
        REQUIRE(db.execute(
            "INSERT INTO check_results (service_id, checked_at, success, status, status_code, latency_ms) "
            "VALUES (?, ?, ?, ?, 200, ?)",
            {service, at, success ? "1" : "0", success ? "up" : "down", std::to_string(latency)}));
    }

    std::string at(std::time_t base, std::int64_t offset)
    {
        return format_utc_timestamp(base + offset);
    }

} // namespace

TEST_CASE("analytics window parsing applies defaults and validates")
{
    AnalyticsWindow window;
    std::string error;

    REQUIRE(parse_analytics_window("", "", window, error));
    auto const default_to   = parse_utc_timestamp(window.to);
    auto const default_from = parse_utc_timestamp(window.from);
    REQUIRE(default_to.has_value());
    REQUIRE(default_from.has_value());
    CHECK((*default_to - *default_from) == (7 * 86400));

    REQUIRE(parse_analytics_window("2026-12-01T00:00:00Z", "", window, error));
    CHECK((window.from) == ("2026-12-01T00:00:00Z"));
    CHECK(parse_utc_timestamp(window.to).has_value());

    // to-only shifts from to the preceding 7 days.
    REQUIRE(parse_analytics_window("", "2026-12-08T00:00:00Z", window, error));
    CHECK((window.from) == ("2026-12-01T00:00:00Z"));
    CHECK((window.to) == ("2026-12-08T00:00:00Z"));

    CHECK_FALSE(parse_analytics_window("yesterday", "", window, error));
    CHECK_FALSE(parse_analytics_window("2026-12-08T00:00:00Z", "2026-12-01T00:00:00Z", window, error));
}

TEST_CASE("analytics clips downtime to the window and excludes open incidents from mttr")
{
    auto dir = unique_temp_dir();
    SqliteDb db(dir / "pinghq.db");
    create_incident_schema(db);
    auto const base = std::time_t{1764547200}; // fixed base, offsets below
    // Entirely before the window: ignored for downtime.
    insert_incident(db, "web", at(base, -1000), at(base, -500));
    // Spanning the start: clipped to 100 s.
    insert_incident(db, "web", at(base, -100), at(base, 100));
    // Fully inside: 200 s, closed in window -> mttr sample 200.
    insert_incident(db, "web", at(base, 200), at(base, 400));
    // Open incident: counts to now/to, not in mttr.
    insert_incident(db, "web", at(base, 500), "");

    AnalyticsWindow window;
    window.from       = at(base, 0);
    window.to         = at(base, 1000);
    auto const report = compute_analytics(db, nullptr, {{"web", "Web"}}, window);
    REQUIRE((report.services.size()) == (1));
    auto const & web = report.services[0];
    CHECK((web.downtime_seconds) == (100 + 200 + 500));
    REQUIRE(web.mttr_seconds.has_value());
    CHECK((*web.mttr_seconds) == (200));
    CHECK((web.longest_incident_seconds) == (500));
    CHECK((web.incidents_open) == (1));
    CHECK((web.incidents_closed) == (2)); // spanning + fully-inside incidents close in the window
    CHECK((web.uptime_percent) == (std::nullopt));
}

TEST_CASE("analytics aggregates check history into uptime, failures and latency")
{
    auto dir = unique_temp_dir();
    SqliteDb db(dir / "pinghq.db");
    create_incident_schema(db);
    SqliteDb history(dir / "check_history.db");
    create_history_schema(history);
    auto const base = std::time_t{1764547200};
    insert_check(history, "web", at(base, 10), true, 10.0);
    insert_check(history, "web", at(base, 20), true, 20.0);
    insert_check(history, "web", at(base, 30), false, 30.0);
    insert_check(history, "api", at(base, 40), true, 5.0);
    // Outside the window: excluded.
    insert_check(history, "web", at(base, -10), false, 100.0);

    AnalyticsWindow window;
    window.from       = at(base, 0);
    window.to         = at(base, 100);
    auto const report = compute_analytics(db, &history, {{"web", "Web"}, {"api", "Api"}}, window);
    REQUIRE((report.services.size()) == (2)); // both listed, even without incidents
    auto const & web = report.services[0];
    CHECK((web.checks) == (3));
    CHECK((web.failures) == (1));
    CHECK(web.uptime_percent.has_value());
    CHECK(*web.uptime_percent > 66.6);
    CHECK(*web.uptime_percent < 66.7);
    CHECK((*web.avg_latency_ms) == (20.0));
    CHECK((web.incidents_open) == (0));
    CHECK((web.mttr_seconds) == (std::nullopt));

    CHECK((report.overall.checks) == (4));
    CHECK((report.overall.failures) == (1));
    CHECK((*report.overall.avg_latency_ms) == (16.25));
}

TEST_CASE("analytics reports services seen only in data and handles empty sources")
{
    auto dir = unique_temp_dir();
    SqliteDb db(dir / "pinghq.db");
    create_incident_schema(db);
    auto const base = std::time_t{1764547200};
    insert_incident(db, "legacy", at(base, 10), at(base, 20));

    AnalyticsWindow window;
    window.from       = at(base, 0);
    window.to         = at(base, 100);
    auto const report = compute_analytics(db, nullptr, {}, window);
    REQUIRE((report.services.size()) == (1));
    CHECK((report.services[0].service_id) == ("legacy"));
    CHECK((report.overall.incidents_closed) == (1));
    CHECK((report.overall.checks) == (std::nullopt));

    // Empty databases: no crash, overall zeroed.
    SqliteDb empty_db(unique_temp_dir() / "empty.db");
    create_incident_schema(empty_db);
    auto const empty = compute_analytics(empty_db, nullptr, {{"web", "Web"}}, window);
    CHECK((empty.overall.incidents_closed) == (0));
    CHECK((empty.services.size()) == (1));
}

namespace
{

    struct AnalyticsWebSetup
    {
            std::filesystem::path dir;
            Storage storage;
            Config cfg;
            WebServer server;
            // Recent enough to survive the default 90-day incident retention.
            std::time_t base = std::time(nullptr) - 3600;

            AnalyticsWebSetup() : dir(unique_temp_dir()), server(storage)
            {
                {
                    SqliteDb db(dir / "pinghq.db");
                    create_incident_schema(db);
                    insert_incident(db, "web", at(base, 10), at(base, 20));
                }
                {
                    SqliteDb history(dir / "check_history.db");
                    create_history_schema(history);
                    insert_check(history, "web", at(base, 15), true, 5.0);
                    insert_check(history, "web", at(base, 16), false, 7.0);
                }
                auto svc  = std::make_shared<Service>();
                svc->id   = "web";
                svc->name = "Web";
                cfg.services.push_back(svc);
                storage.set_services({svc});
                cfg.web.enabled = true;
                cfg.web.bind    = "127.0.0.1";
                cfg.web.port    = 0;
                cfg.data_dir    = dir.string();
                server.start(cfg);
            }

            std::uint16_t port() const
            {
                return server.port();
            }

            std::string window_query() const
            {
                return "?from=" + urlencode(at(base, 0)) + "&to=" + urlencode(at(base, 100));
            }
    };

} // namespace

TEST_CASE("analytics routes require a session")
{
    AnalyticsWebSetup t;
    CHECK((http_get(t.port(), "/api/v1/analytics").status) == (401));
    CHECK((http_get(t.port(), "/admin/analytics").status) == (303));
}

TEST_CASE("analytics json reports incident and check kpis")
{
    AnalyticsWebSetup t;
    auto const session = login_as_admin(t.port(), t.dir);

    auto const response = http_get(t.port(), "/api/v1/analytics" + t.window_query(), session);
    REQUIRE((response.status) == (200));
    CHECK(response.content_type.find("application/json") != std::string::npos);
    CHECK(response.body.find("\"incidents_closed\": 1") != std::string::npos);
    CHECK(response.body.find("\"uptime_percent\": 50.00") != std::string::npos);
    CHECK(response.body.find("\"checks\": 2") != std::string::npos);
    CHECK(response.body.find("\"failures\": 1") != std::string::npos);
    CHECK(response.body.find("\"service_id\": \"web\"") != std::string::npos);

    CHECK((http_get(t.port(), "/api/v1/analytics?from=yesterday", session).status) == (400));
}

TEST_CASE("analytics admin page renders the report")
{
    AnalyticsWebSetup t;
    auto const session = login_as_admin(t.port(), t.dir);
    auto const page    = http_get(t.port(), "/admin/analytics" + t.window_query(), session);
    REQUIRE((page.status) == (200));
    CHECK(page.body.find("<h1>Analytics</h1>") != std::string::npos);
    CHECK(page.body.find("Web") != std::string::npos);
    CHECK(page.body.find("50.00%") != std::string::npos);
    CHECK(page.body.find("MTTR") != std::string::npos);
}

TEST_CASE("analytics rejects impossible timestamps and invalid windows")
{
    // Feb 31 normalizes under timegm, so the round-trip check must reject it.
    CHECK_FALSE(parse_utc_timestamp("2026-02-31T00:00:00Z").has_value());
    CHECK_FALSE(parse_utc_timestamp("2026-12-01T00:00:00X").has_value());
    CHECK((utc_iso_seconds_ago(0).size()) == (20U));

    AnalyticsWindow window;
    std::string error;
    // "to" is validated even when "from" is provided.
    CHECK_FALSE(parse_analytics_window("2026-12-01T00:00:00Z", "bad", window, error));
}

TEST_CASE("analytics skips malformed rows and duplicate service entries")
{
    auto dir = unique_temp_dir();
    SqliteDb db(dir / "pinghq.db");
    create_incident_schema(db);
    auto const base = std::time_t{1764547200};
    insert_incident(db, "web", "not-a-timestamp", at(base, 50));
    insert_incident(db, "web", at(base, 10), "not-a-timestamp"); // treated as open
    insert_incident(db, "web", at(base, 20), at(base, 30));

    AnalyticsWindow window;
    window.from = at(base, 0);
    window.to   = at(base, 100);
    // An invalid window yields an empty report instead of throwing.
    AnalyticsWindow bad;
    bad.from = "bad";
    bad.to   = "worse";
    CHECK(compute_analytics(db, nullptr, {}, bad).services.empty());

    auto const report = compute_analytics(db, nullptr, {{"web", "Web"}, {"web", "Duplicate"}}, window);
    REQUIRE((report.services.size()) == (1));
    CHECK((report.services[0].name) == ("Web"));
    // The bad opened_at row is skipped; the bad closed_at row counts as open.
    CHECK((report.overall.incidents_open) == (1));
    CHECK((report.overall.incidents_closed) == (1));
}

TEST_CASE("analytics parses the fixed utc timestamp format")
{
    auto const parsed = parse_utc_timestamp("2026-12-01T00:00:00Z");
    REQUIRE(parsed.has_value());
    CHECK((format_utc_timestamp(*parsed)) == ("2026-12-01T00:00:00Z"));
    CHECK_FALSE(parse_utc_timestamp("2026-12-01").has_value());
    CHECK_FALSE(parse_utc_timestamp("2026-13-01T00:00:00Z").has_value());
    CHECK_FALSE(parse_utc_timestamp("").has_value());
}
