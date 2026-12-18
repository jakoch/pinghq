// Copyright 2026 Jens A. Koch.
// SPDX-License-Identifier: MIT
// This file is part of jakoch/pinghq.

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <atomic>
#include <chrono>
#include <cstddef>
#include <ctime>
#include <filesystem>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "core/check/CheckResult.h"
#include "core/config/Config.h"
#include "core/db/SqliteDb.h"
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

} // namespace

TEST_CASE("incident manager enforces one open incident and valid service id")
{
    auto dir = unique_temp_dir();
    SqliteDb db(dir / "pinghq.db");
    Storage storage;
    auto svc = make_service("web");
    storage.set_services({svc});
    IncidentManager im(db, storage);
    im.ensure_schema();
    CHECK_THROWS_AS(im.create("missing", "down", "x"), IncidentError);
    CHECK_THROWS_AS(im.create("web", "bogus", "x"), IncidentError);
    int id = im.create("web", "maintenance", "planned <work>");
    CHECK((id) > (0));
    CHECK(svc->is_in_maintenance);
    CHECK(svc->status_before_incident.has_value());
    CHECK_THROWS_AS(im.create("web", "down", "second"), IncidentError);
    CHECK(im.close(id));
    CHECK_FALSE(im.close(id));
    CHECK_FALSE(svc->is_in_maintenance);
    CHECK(svc->status_before_incident == std::nullopt);
}

TEST_CASE("incident mutations emit sink events and bump storage revision")
{
    auto dir = unique_temp_dir();
    SqliteDb db(dir / "pinghq.db");
    Storage storage;
    auto svc = make_service("web");
    storage.set_services({svc});
    IncidentManager im(db, storage);
    im.ensure_schema();

    std::vector<std::string> events;
    std::vector<IncidentSnapshot> snapshots;
    im.set_event_sink([&](std::string_view event, IncidentSnapshot const & incident) {
        events.emplace_back(event);
        snapshots.push_back(incident);
    });

    auto const revision_before = storage.revision();
    int const id               = im.create("web", "down", "outage");
    REQUIRE((events.size()) == (1));
    CHECK((events.back()) == ("incident.created"));
    CHECK((snapshots.back().id) == (id));
    CHECK((storage.revision()) > (revision_before));

    CHECK(im.update(id, std::string("new description")));
    REQUIRE((events.size()) == (2));
    CHECK((events.back()) == ("incident.updated"));
    CHECK((snapshots.back().description) == ("new description"));

    CHECK(im.close(id));
    REQUIRE((events.size()) == (3));
    CHECK((events.back()) == ("incident.closed"));
    CHECK_FALSE(snapshots.back().closed_at.empty());
}

TEST_CASE("open incidents reapply on restart")
{
    auto dir = unique_temp_dir();
    SqliteDb db(dir / "pinghq.db");
    Storage storage;
    auto svc = make_service("web");
    storage.set_services({svc});
    IncidentManager first(db, storage);
    first.ensure_schema();
    first.create("web", "down", "outage");
    Storage fresh;
    auto svc2 = make_service("web", ServiceStatus::Unknown);
    fresh.set_services({svc2});
    IncidentManager second(db, fresh);
    second.ensure_schema();
    second.reapply_open_incidents();
    CHECK(svc2->status == ServiceStatus::Down);
    CHECK(svc2->status_before_incident.has_value());
    CHECK_FALSE(svc2->is_in_maintenance);
}

TEST_CASE("incidents persist and escape safely")
{
    auto dir                      = unique_temp_dir();
    std::string const description = "a\"b <script> naïve";
    {
        SqliteDb db(dir / "pinghq.db");
        Storage storage;
        auto svc = make_service("web");
        storage.set_services({svc});
        IncidentManager im(db, storage);
        im.ensure_schema();
        int id = im.create("web", "down", description);
        REQUIRE(id > 0);
        REQUIRE(im.list(false).size() == 1);
        CHECK(im.list(false)[0].description == description);
        CHECK((im.list(true).size()) == (1));
    }
    // Reopen the same database: values were bound, not interpolated, and survive.
    SqliteDb db(dir / "pinghq.db");
    Storage storage;
    IncidentManager im(db, storage);
    im.ensure_schema();
    auto const incidents = im.list(false);
    REQUIRE(incidents.size() == 1);
    auto const & incident = incidents[0];
    CHECK(incident.description == description);
    CHECK((incident.service_id) == ("web"));
    CHECK((incident.status) == ("down"));
    CHECK(incident.closed_at.empty());
    CHECK_FALSE(incident.opened_at.empty());
    CHECK(im.close(incident.id));
    CHECK(im.list(true).empty());
    REQUIRE(im.list(false).size() == 1);
    CHECK_FALSE(im.list(false)[0].closed_at.empty());
}

TEST_CASE("incident descriptions are trimmed and bounded")
{
    auto dir = unique_temp_dir();
    SqliteDb db(dir / "pinghq.db");
    Storage storage;
    storage.set_services({make_service("web")});
    IncidentManager im(db, storage);
    im.ensure_schema();

    CHECK_THROWS_AS(im.create("web", "down", std::string(2001, 'x')), IncidentError);
    int const id = im.create("web", "down", "  padded  ");
    REQUIRE(id > 0);
    REQUIRE(im.list(false).size() == 1);
    CHECK((im.list(false)[0].description) == ("padded"));
    REQUIRE(im.close(id));
    CHECK((im.create("web", "down", std::string(2000, 'x'))) > (0));
}

TEST_CASE("checks do not override an active incident status")
{
    auto dir = unique_temp_dir();
    SqliteDb db(dir / "pinghq.db");
    Storage storage;
    auto svc               = make_service("web");
    svc->failure_threshold = 1;
    storage.set_services({svc});
    IncidentManager im(db, storage);
    im.ensure_schema();
    int const id = im.create("web", "down", "outage");
    REQUIRE(id > 0);
    REQUIRE(svc->status == ServiceStatus::Down);

    CheckResult const ok{true, 200, 7.5, ""};
    storage.commit(*svc, ok);
    CHECK(svc->status == ServiceStatus::Down);
    CHECK(svc->latency_ms == 7.5);
    CHECK(svc->last_checked.has_value());
    CHECK((svc->last_checked->size()) == (20));
    CHECK(svc->error_message.empty());
    CHECK((svc->consecutive_successes) == (1));
    CHECK((svc->consecutive_failures) == (0));

    REQUIRE(im.close(id));
    CHECK(svc->status == ServiceStatus::Up);
    CheckResult const fail{false, 0, 9.0, "timeout"};
    storage.commit(*svc, fail);
    CHECK(svc->status == ServiceStatus::Down);
    CHECK((svc->error_message) == ("timeout"));
}

TEST_CASE("reapply ignores incidents for services no longer configured")
{
    auto dir = unique_temp_dir();
    SqliteDb db(dir / "pinghq.db");
    Storage storage;
    storage.set_services({make_service("web")});
    IncidentManager first(db, storage);
    first.ensure_schema();
    first.create("web", "maintenance", "planned");
    // Unknown service ids are rejected by create(), so insert the historical
    // row directly to model a service that was dropped from config.
    CHECK(db.execute(
        "INSERT INTO incidents (service_id, status, description, opened_at) "
        "VALUES (?, ?, ?, ?)",
        {"removed", "down", "old", "2026-11-29T00:00:00Z"}));

    Storage fresh;
    auto svc = make_service("web");
    fresh.set_services({svc});
    IncidentManager second(db, fresh);
    second.ensure_schema();
    second.reapply_open_incidents();
    REQUIRE(svc->status_before_incident.has_value());
    CHECK(svc->status_before_incident.value() == ServiceStatus::Up);
    CHECK(svc->is_in_maintenance);
    CHECK(svc->status == ServiceStatus::Up);
    CHECK((second.list(true).size()) == (2));
}

TEST_CASE("incident events attach only to an open incident")
{
    auto dir = unique_temp_dir();
    SqliteDb db(dir / "pinghq.db");
    Storage storage;
    storage.set_services({make_service("web")});
    IncidentManager im(db, storage);
    im.ensure_schema();

    CHECK_FALSE(im.append_event("web", "flap_start", "no incident yet"));
    CHECK_THROWS_AS(im.append_event("web", "bogus", "x"), IncidentError);

    int const id = im.create("web", "down", "outage");
    REQUIRE(id > 0);
    CHECK(im.append_event("web", "flap_start", "  flapping started  "));
    CHECK(im.append_event("web", "flap_stop", "stabilized"));

    auto const incident = im.list(false).at(0);
    REQUIRE(incident.events.size() == 2);
    CHECK((incident.events[0].kind) == ("flap_start"));
    CHECK((incident.events[0].message) == ("flapping started"));
    CHECK((incident.events[0].incident_id) == (id));
    CHECK_FALSE(incident.events[0].created_at.empty());
    CHECK((incident.events[1].kind) == ("flap_stop"));

    REQUIRE(im.close(id));
    CHECK_FALSE(im.append_event("web", "flap_start", "too late"));
}

TEST_CASE("incident event messages are capped")
{
    auto dir = unique_temp_dir();
    SqliteDb db(dir / "pinghq.db");
    Storage storage;
    storage.set_services({make_service("web")});
    IncidentManager im(db, storage);
    im.ensure_schema();
    REQUIRE(im.create("web", "down", "outage") > 0);
    CHECK(im.append_event("web", "flap_start", std::string(600, 'x')));
    CHECK((im.list(false).at(0).events.at(0).message.size()) == (500));
}

TEST_CASE("concurrent incident event appends and reads are serialized")
{
    auto dir = unique_temp_dir();
    SqliteDb db(dir / "pinghq.db");
    Storage storage;
    storage.set_services({make_service("web")});
    IncidentManager im(db, storage);
    im.ensure_schema();
    REQUIRE(im.create("web", "down", "outage") > 0);

    std::atomic<bool> failed{false};
    std::thread writer([&] {
        for (int i = 0; i < 50; ++i) {
            try {
                (void)im.append_event("web", "flap_start", "event");
            } catch (...) {
                failed.store(true);
            }
        }
    });
    std::thread reader([&] {
        for (int i = 0; i < 50; ++i) {
            try {
                (void)im.list(false);
            } catch (...) {
                failed.store(true);
            }
        }
    });
    writer.join();
    reader.join();

    CHECK_FALSE(failed.load());
    CHECK((im.list(false).at(0).events.size()) == (50));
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

    int open_incident(IncidentManager& im, std::string const & id, std::string const & status = "down")
    {
        int const n = im.create(id, status, "x");
        im.close(n);
        return n;
    }

} // namespace

TEST_CASE("incident retention purges closed older than N days")
{
    auto dir = unique_temp_dir();
    SqliteDb db(dir / "pinghq.db");
    Storage storage;
    storage.set_services({make_service("web"), make_service("api")});
    IncidentManager im(db, storage);
    im.ensure_schema();

    IncidentRetention r;
    r.incident_retention_days = 90;
    r.max_closed_incidents    = 0;
    im.set_retention(r);

    std::time_t const now = std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
    int const old_closed  = open_incident(im, "web");
    int const recent      = open_incident(im, "api");
    // ancient open incident on web
    int const ancient_open = im.create("web", "down", "ancient open");

    db.execute("UPDATE incidents SET closed_at=? WHERE id=?", {utc_at(now - 91LL * 86400), std::to_string(old_closed)});
    db.execute("UPDATE incidents SET closed_at=? WHERE id=?", {utc_at(now - 10LL * 86400), std::to_string(recent)});
    db.execute(
        "UPDATE incidents SET opened_at=? WHERE id=?", {utc_at(now - 365LL * 86400), std::to_string(ancient_open)});

    im.cleanup();

    auto const all = im.list(false);
    // old closed removed; recent closed kept; ancient OPEN kept
    CHECK((all.size()) == (2));
    for (auto const & inc : all) {
        CHECK(inc.id != old_closed);
    }
    bool found_recent = false, found_open = false;
    for (auto const & inc : all) {
        found_recent = found_recent || inc.id == recent;
        found_open   = found_open || inc.id == ancient_open;
    }
    CHECK(found_recent);
    CHECK(found_open);
}

TEST_CASE("incident retention keeps boundary closed_at")
{
    auto dir = unique_temp_dir();
    SqliteDb db(dir / "pinghq.db");
    Storage storage;
    storage.set_services({make_service("web")});
    IncidentManager im(db, storage);
    im.ensure_schema();

    IncidentRetention r;
    r.incident_retention_days = 90;
    r.max_closed_incidents    = 0;
    im.set_retention(r);

    int const id = open_incident(im, "web");
    // exactly at cutoff: now - 90 days (approx; seconds truncated). use 1s inside boundary safety.
    std::time_t const now = std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
    db.execute("UPDATE incidents SET closed_at=? WHERE id=?", {utc_at(now - 90LL * 86400 + 1), std::to_string(id)});
    im.cleanup();
    CHECK((im.list(false).size()) == (1));
}

TEST_CASE("incident cap removes oldest closed beyond limit")
{
    auto dir = unique_temp_dir();
    SqliteDb db(dir / "pinghq.db");
    Storage storage;
    storage.set_services({make_service("web")});
    IncidentManager im(db, storage);
    im.ensure_schema();

    // disable age purge; test cap only
    std::time_t const now = std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
    std::vector<int> ids;
    for (int i = 0; i < 5; ++i) {
        int const id = open_incident(im, "web");
        ids.push_back(id);
        // stagger closed_at oldest..newest
        db.execute("UPDATE incidents SET closed_at=? WHERE id=?", {utc_at(now - (10 - i) * 60), std::to_string(id)});
    }
    int const open_one = im.create("web", "down", "open"); // not counted

    IncidentRetention r;
    r.incident_retention_days = 0;
    r.max_closed_incidents    = 2;
    im.set_retention(r);
    im.cleanup();

    auto const all = im.list(false);
    // 2 newest closed (ids[3], ids[4]) + 1 open
    CHECK((all.size()) == (3));
    bool has_open = false, has_newest1 = false, has_newest2 = false;
    for (auto const & inc : all) {
        has_open    = has_open || inc.id == open_one;
        has_newest1 = has_newest1 || inc.id == ids[3];
        has_newest2 = has_newest2 || inc.id == ids[4];
    }
    CHECK(has_open);
    CHECK(has_newest1);
    CHECK(has_newest2);
}

TEST_CASE("incident retention purge cascades events")
{
    auto dir = unique_temp_dir();
    SqliteDb db(dir / "pinghq.db");
    Storage storage;
    storage.set_services({make_service("web")});
    IncidentManager im(db, storage);
    im.ensure_schema();

    int const eid = im.create("web", "down", "z");
    CHECK(im.append_event("web", "flap_start", "unstable"));
    im.close(eid);
    std::time_t const now = std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
    db.execute("UPDATE incidents SET closed_at=? WHERE id=?", {utc_at(now - 100LL * 86400), std::to_string(eid)});

    IncidentRetention r;
    r.incident_retention_days = 90;
    r.max_closed_incidents    = 0;
    im.set_retention(r);
    im.cleanup();

    CHECK(im.list(false).empty());
    auto const orphan_events = db.query("SELECT id FROM incident_events WHERE incident_id=?", {std::to_string(eid)});
    CHECK(orphan_events.empty());
    CHECK(db.query("SELECT id FROM incident_events", {}).empty());
}

TEST_CASE("retention disabled is no-op")
{
    auto dir = unique_temp_dir();
    SqliteDb db(dir / "pinghq.db");
    Storage storage;
    storage.set_services({make_service("web")});
    IncidentManager im(db, storage);
    im.ensure_schema();
    int const id          = open_incident(im, "web");
    std::time_t const now = std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
    db.execute("UPDATE incidents SET closed_at=? WHERE id=?", {utc_at(now - 9999LL * 86400), std::to_string(id)});

    IncidentRetention r;
    r.incident_retention_days = 0;
    r.max_closed_incidents    = 0;
    im.set_retention(r);
    im.cleanup();
    CHECK((im.list(false).size()) == (1));

    im.cleanup(); // idempotent
    CHECK((im.list(false).size()) == (1));
}

TEST_CASE("periodic cleanup runs without traffic")
{
    auto dir = unique_temp_dir();
    SqliteDb db(dir / "pinghq.db");
    Storage storage;
    storage.set_services({make_service("web")});
    IncidentManager im(db, storage);

    IncidentRetention r;
    r.incident_retention_days  = 1; // purge closed older than 1 day
    r.max_closed_incidents     = 0;
    r.cleanup_interval_seconds = 1; // 1s periodic
    im.set_retention(r);
    im.ensure_schema();

    int const id = im.create("web", "down", "x");
    im.close(id);
    std::time_t const now = std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
    db.execute("UPDATE incidents SET closed_at=? WHERE id=?", {utc_at(now - 2LL * 86400), std::to_string(id)});
    REQUIRE(im.list(false).size() == 1); // present right after backdating (periodic hasn't ticked)

    // no incident calls afterwards; periodic must remove it on its own
    auto const deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    bool removed        = false;
    while (std::chrono::steady_clock::now() < deadline) {
        // poll list (read-only) is allowed; require no mutating incident calls
        if (im.list(false).empty()) {
            removed = true;
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    CHECK(removed);
    // explicitly not using start_periodic_cleanup name here; ensure_schema started it
}

TEST_CASE("periodic cleanup can be stopped")
{
    auto dir = unique_temp_dir();
    SqliteDb db(dir / "pinghq.db");
    Storage storage;
    storage.set_services({make_service("web")});
    IncidentManager im(db, storage);
    IncidentRetention r;
    r.cleanup_interval_seconds = 1;
    im.set_retention(r);
    im.ensure_schema();
    im.stop_periodic_cleanup();
    CHECK(true); // no hang/crash on stop; destructor must not double-join
}

TEST_CASE("concurrent cleanup close append list are serialized")
{
    auto dir = unique_temp_dir();
    SqliteDb db(dir / "pinghq.db");
    Storage storage;
    storage.set_services({make_service("web")});
    IncidentManager im(db, storage);
    IncidentRetention r;
    r.incident_retention_days  = 1;
    r.max_closed_incidents     = 5;
    r.cleanup_interval_seconds = 86400;
    im.set_retention(r);
    im.ensure_schema();

    std::atomic<bool> failed{false};
    std::thread cleaner([&] {
        for (int i = 0; i < 25; ++i) {
            try {
                im.cleanup();
            } catch (...) {
                failed.store(true);
            }
        }
    });
    std::thread writer([&] {
        for (int i = 0; i < 25; ++i) {
            try {
                int id = im.create("web", "down", "x");
                (void)im.append_event("web", "flap_start", "e");
                (void)im.close(id);
            } catch (...) {
                failed.store(true);
            }
        }
    });
    std::thread reader([&] {
        for (int i = 0; i < 25; ++i) {
            try {
                (void)im.list(false);
            } catch (...) {
                failed.store(true);
            }
        }
    });
    cleaner.join();
    writer.join();
    reader.join();
    CHECK_FALSE(failed.load());
    // DB not corrupt; list works
    (void)im.list(false);
}

TEST_CASE("concurrent close on same id returns true exactly once")
{
    auto dir = unique_temp_dir();
    SqliteDb db(dir / "pinghq.db");
    Storage storage;
    auto svc = make_service("web");
    storage.set_services({svc});
    IncidentManager im(db, storage);
    im.ensure_schema();
    ServiceStatus const pre = svc->status; // before create() applies the incident override
    int const id            = im.create("web", "down", "x");

    std::atomic<int> trues{0};
    std::atomic<bool> failed{false};
    std::thread t1([&] {
        try {
            if (im.close(id))
                trues.fetch_add(1);
        } catch (...) {
            failed.store(true);
        }
    });
    std::thread t2([&] {
        try {
            if (im.close(id))
                trues.fetch_add(1);
        } catch (...) {
            failed.store(true);
        }
    });
    t1.join();
    t2.join();

    CHECK_FALSE(failed.load());
    CHECK((trues.load()) == (1)); // exactly one winner
    // cppcheck-suppress knownConditionTrueFalse
    CHECK(svc->status == pre); // service restored once, not reset to Unknown
    CHECK_FALSE(svc->status_before_incident.has_value());
}

TEST_CASE("close succeeds and does not throw when retention cleanup fails")
{
    auto dir = unique_temp_dir();
    SqliteDb db(dir / "pinghq.db");
    Storage storage;
    storage.set_services({make_service("web")});
    IncidentManager im(db, storage);
    im.ensure_schema();
    int const id = im.create("web", "down", "x");
    // an ancient closed incident to purge + broken event table => cleanup would throw
    std::time_t const now = std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
    db.execute(
        "INSERT INTO incidents (service_id, status, description, opened_at, closed_at) VALUES (?, ?, ?, ?, ?)",
        {"web", "down", "old", utc_at(now - 9999LL * 86400), utc_at(now - 9999LL * 86400)});
    db.exec("DROP TABLE incident_events");

    bool result = false;
    CHECK_NOTHROW(result = im.close(id)); // close already happened; cleanup hiccup must not propagate
    CHECK(result);
    auto const rows = db.query("SELECT closed_at FROM incidents WHERE id=?", {std::to_string(id)});
    REQUIRE(rows.size() == 1);
    CHECK_FALSE(rows[0][0].empty()); // incident is closed in DB
}

TEST_CASE("config maintenance ORs with incident maintenance")
{
    auto dir = unique_temp_dir();
    SqliteDb db(dir / "pinghq.db");
    Storage storage;
    auto svc               = make_service("web");
    svc->maintenance       = true;
    svc->is_in_maintenance = true; // effective from config
    storage.set_services({svc});
    IncidentManager im(db, storage);
    im.ensure_schema();

    // effective from start, before any incident
    CHECK(svc->is_in_maintenance);
    CHECK(svc->maintenance);
    CHECK_FALSE(svc->incident_maintenance);

    // maintenance incident on top
    int const id = im.create("web", "maintenance", "window");
    CHECK(svc->is_in_maintenance);
    CHECK(svc->incident_maintenance);

    // closing clears ONLY incident part; config keeps it in maintenance
    REQUIRE(im.close(id));
    CHECK_FALSE(svc->incident_maintenance);
    CHECK(svc->maintenance);
    CHECK(svc->is_in_maintenance); // still effective!
}

TEST_CASE("closing incident on non-config-maintenance service clears effective maintenance")
{
    auto dir = unique_temp_dir();
    SqliteDb db(dir / "pinghq.db");
    Storage storage;
    auto svc = make_service("web");
    storage.set_services({svc});
    IncidentManager im(db, storage);
    im.ensure_schema();

    int const id = im.create("web", "maintenance", "window");
    CHECK(svc->is_in_maintenance);
    REQUIRE(im.close(id));
    CHECK_FALSE(svc->is_in_maintenance);
}

TEST_CASE("config maintenance + down incident + close -> maintenance")
{
    auto dir = unique_temp_dir();
    SqliteDb db(dir / "pinghq.db");
    Storage storage;
    auto svc               = make_service("web");
    svc->maintenance       = true;
    svc->is_in_maintenance = true;
    storage.set_services({svc});
    IncidentManager im(db, storage);
    im.ensure_schema();

    int const id = im.create("web", "down", "outage");
    CHECK(svc->status == ServiceStatus::Down);
    CHECK(svc->is_in_maintenance); // config maintenance still effective
    REQUIRE(im.close(id));
    CHECK(svc->is_in_maintenance); // after close, config maintenance remains
}

TEST_CASE("reapply_open_incidents merges and never clobbers config maintenance")
{
    auto dir     = unique_temp_dir();
    auto db_path = dir / "pinghq.db";
    {
        SqliteDb db(db_path);
        Storage storage;
        storage.set_services({make_service("web")});
        IncidentManager im(db, storage);
        im.ensure_schema();
        int const id = im.create("web", "maintenance", "x");
        (void)id;
    }
    {
        SqliteDb db(db_path);
        Storage storage;
        auto svc               = make_service("web");
        svc->maintenance       = true;
        svc->is_in_maintenance = true;
        storage.set_services({svc});
        IncidentManager im(db, storage);
        im.ensure_schema();
        im.reapply_open_incidents();
        CHECK(svc->incident_maintenance);
        CHECK(svc->maintenance);
        CHECK(svc->is_in_maintenance);
    }
}

TEST_CASE("get returns nullopt for unknown incident id")
{
    auto dir = unique_temp_dir();
    SqliteDb db(dir / "pinghq.db");
    Storage storage;
    storage.set_services({make_service("web")});
    IncidentManager im(db, storage);
    im.ensure_schema();

    CHECK_FALSE(im.get(0).has_value());
    CHECK_FALSE(im.get(-1).has_value());
    CHECK_FALSE(im.get(9999).has_value());

    int const id = im.create("web", "down", "outage");
    REQUIRE(id > 0);
    CHECK(im.get(id).has_value());
    CHECK_FALSE(im.get(id + 100).has_value());
}

TEST_CASE("get returns created incident including events")
{
    auto dir = unique_temp_dir();
    SqliteDb db(dir / "pinghq.db");
    Storage storage;
    storage.set_services({make_service("web")});
    IncidentManager im(db, storage);
    im.ensure_schema();

    int const id = im.create("web", "maintenance", "  planned work  ");
    REQUIRE(id > 0);
    REQUIRE(im.append_event("web", "flap_start", "flapping started"));
    REQUIRE(im.append_event("web", "flap_stop", "stabilized"));

    auto const snapshot = im.get(id);
    REQUIRE(snapshot.has_value());
    CHECK((snapshot->id) == (id));
    CHECK((snapshot->service_id) == ("web"));
    CHECK((snapshot->status) == ("maintenance"));
    CHECK((snapshot->description) == ("planned work")); // create trims
    CHECK_FALSE(snapshot->opened_at.empty());
    CHECK(snapshot->closed_at.empty()); // open incident

    REQUIRE(snapshot->events.size() == 2);
    CHECK((snapshot->events[0].id) == (1));
    CHECK((snapshot->events[0].incident_id) == (id));
    CHECK((snapshot->events[0].kind) == ("flap_start"));
    CHECK((snapshot->events[0].message) == ("flapping started"));
    CHECK_FALSE(snapshot->events[0].created_at.empty());
    CHECK((snapshot->events[1].kind) == ("flap_stop"));
    CHECK((snapshot->events[1].message) == ("stabilized"));
}

TEST_CASE("update trims description, persists, and returns false for unknown id")
{
    auto dir = unique_temp_dir();
    SqliteDb db(dir / "pinghq.db");
    Storage storage;
    storage.set_services({make_service("web")});
    IncidentManager im(db, storage);
    im.ensure_schema();

    int const id = im.create("web", "down", "original");
    REQUIRE(id > 0);

    CHECK(im.update(id, std::string("  revised description  ")));

    auto const snapshot = im.get(id);
    REQUIRE(snapshot.has_value());
    CHECK((snapshot->description) == ("revised description"));
    CHECK((im.list(false).at(0).description) == ("revised description")); // persisted

    CHECK_FALSE(im.update(id + 100, std::string("nope"))); // no such incident
    CHECK_FALSE(im.update(0, std::string("nope")));
    CHECK_FALSE(im.update(-1, std::string("nope")));

    // failed update leaves the incident untouched
    auto const after = im.get(id);
    REQUIRE(after.has_value());
    CHECK((after->description) == ("revised description"));
}

TEST_CASE("update rejects description longer than 2000 characters")
{
    auto dir = unique_temp_dir();
    SqliteDb db(dir / "pinghq.db");
    Storage storage;
    storage.set_services({make_service("web")});
    IncidentManager im(db, storage);
    im.ensure_schema();

    int const id = im.create("web", "down", "original");
    REQUIRE(id > 0);

    CHECK_THROWS_AS(im.update(id, std::string(2001, 'x')), IncidentError);

    // exactly 2000 is fine; trimmed length is what counts
    CHECK(im.update(id, std::string(2000, 'x')));

    // a thrown update does not modify the stored description
    CHECK_THROWS_AS(im.update(id, std::string(2001, 'y')), IncidentError);
    auto const snapshot = im.get(id);
    REQUIRE(snapshot.has_value());
    CHECK((snapshot->description) == (std::string(2000, 'x')));
}

TEST_CASE("update on closed incident updates description without reopening")
{
    auto dir = unique_temp_dir();
    SqliteDb db(dir / "pinghq.db");
    Storage storage;
    auto svc = make_service("web");
    storage.set_services({svc});
    IncidentManager im(db, storage);
    im.ensure_schema();

    int const id = im.create("web", "down", "outage");
    REQUIRE(id > 0);
    REQUIRE(im.close(id));

    auto const before = im.get(id);
    REQUIRE(before.has_value());
    REQUIRE_FALSE(before->closed_at.empty());
    CHECK(im.list(true).empty());

    CHECK(im.update(id, std::string("postmortem summary")));

    auto const after = im.get(id);
    REQUIRE(after.has_value());
    CHECK((after->description) == ("postmortem summary"));
    CHECK((after->closed_at) == (before->closed_at)); // closure unchanged
    CHECK((after->status) == (before->status));       // no reopening / status change
    CHECK((after->service_id) == (before->service_id));
    CHECK((after->opened_at) == (before->opened_at));

    CHECK(im.list(true).empty()); // still excluded from the open list
    REQUIRE(im.list(false).size() == 1);
    CHECK((im.list(false).at(0).description) == ("postmortem summary"));
    CHECK((im.list(false).at(0).closed_at) == (before->closed_at));
    CHECK_FALSE(svc->status_before_incident.has_value()); // service not re-locked
}

TEST_CASE("update leaves status, service_id, opened_at, closed_at, and events untouched")
{
    auto dir = unique_temp_dir();
    SqliteDb db(dir / "pinghq.db");
    Storage storage;
    auto svc = make_service("web");
    storage.set_services({svc});
    IncidentManager im(db, storage);
    im.ensure_schema();

    int const id = im.create("web", "down", "original");
    REQUIRE(id > 0);
    REQUIRE(im.append_event("web", "flap_start", "flapping"));
    REQUIRE(im.append_event("web", "flap_stop", "stable"));

    auto const before = im.get(id);
    REQUIRE(before.has_value());
    ServiceStatus const status_before = svc->status;

    CHECK(im.update(id, std::string("revised")));

    auto const after = im.get(id);
    REQUIRE(after.has_value());
    CHECK((after->description) == ("revised")); // only this field changes
    CHECK((after->id) == (before->id));
    CHECK((after->service_id) == (before->service_id));
    CHECK((after->status) == (before->status));
    CHECK((after->opened_at) == (before->opened_at));
    CHECK((after->closed_at) == (before->closed_at));

    REQUIRE(after->events.size() == before->events.size());
    for (std::size_t i = 0; i < before->events.size(); ++i) {
        CHECK((after->events[i].id) == (before->events[i].id));
        CHECK((after->events[i].incident_id) == (before->events[i].incident_id));
        CHECK((after->events[i].kind) == (before->events[i].kind));
        CHECK((after->events[i].message) == (before->events[i].message));
        CHECK((after->events[i].created_at) == (before->events[i].created_at));
    }

    // cppcheck-suppress knownConditionTrueFalse
    CHECK(svc->status == status_before); // service state untouched
}

TEST_CASE("update with nullopt description is a no-op returning whether incident exists")
{
    auto dir = unique_temp_dir();
    SqliteDb db(dir / "pinghq.db");
    Storage storage;
    storage.set_services({make_service("web")});
    IncidentManager im(db, storage);
    im.ensure_schema();

    int const id = im.create("web", "down", "keep me");
    REQUIRE(id > 0);
    REQUIRE(im.append_event("web", "flap_start", "flapping"));

    auto const before = im.get(id);
    REQUIRE(before.has_value());

    CHECK(im.update(id, std::nullopt));

    auto const after = im.get(id);
    REQUIRE(after.has_value());
    CHECK((after->description) == (before->description));
    CHECK((after->service_id) == (before->service_id));
    CHECK((after->status) == (before->status));
    CHECK((after->opened_at) == (before->opened_at));
    CHECK((after->closed_at) == (before->closed_at));
    CHECK((after->events.size()) == (before->events.size()));

    CHECK_FALSE(im.update(id + 100, std::nullopt)); // no-op, no throw, unknown id

    REQUIRE(im.close(id));
    CHECK(im.update(id, std::nullopt)); // works on closed incidents
    CHECK((im.get(id)->description) == ("keep me"));
}
