// Copyright 2026 Jens A. Koch.
// SPDX-License-Identifier: MIT
// This file is part of jakoch/pinghq.

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <filesystem>
#include <memory>
#include <string>

#include "core/config/Config.h"
#include "core/history/CheckHistoryStore.h"
#include "core/storage/Storage.h"
#include "core/web/WebServer.h"
#include "http_client.h"
#include "test_util.h"

namespace
{

    struct HistoryTestSetup
    {
            std::filesystem::path dir;
            Storage storage;
            Config cfg;
            WebServer server;

            HistoryTestSetup() : dir(unique_temp_dir()), server(storage)
            {
                {
                    CheckHistoryStore store(dir / "check_history.db");
                    store.ensure_schema();
                    auto const insert = [&store](
                                            std::string const & svc,
                                            std::string const & ts,
                                            bool ok,
                                            std::string const & status,
                                            int code,
                                            double latency,
                                            std::string const & error) {
                        REQUIRE(store.db().execute(
                            "INSERT INTO check_results "
                            "(service_id, checked_at, success, status, status_code, latency_ms, error_message) "
                            "VALUES (?, ?, ?, ?, ?, ?, ?)",
                            {svc, ts, ok ? "1" : "0", status, std::to_string(code), std::to_string(latency), error}));
                    };
                    insert("web", "2026-12-01T00:00:00Z", true, "up", 200, 5.5, "");
                    insert("web", "2026-12-02T00:00:00Z", true, "up", 200, 7.5, "");
                    insert("api", "2026-12-03T00:00:00Z", false, "down", 500, 1.0, "=cmd|' /C calc'!A0");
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
    };

} // namespace

TEST_CASE("history routes require an admin session")
{
    HistoryTestSetup t;
    // The v1 API reports 401 JSON like the other admin-only v1 reads.
    for (char const * path : {"/api/v1/history", "/api/v1/history.csv"}) {
        auto const response = http_get(t.port(), path);
        CHECK((response.status) == (401));
        CHECK(response.body.find("unauthorized") != std::string::npos);
    }
    // The browser-facing admin page redirects to the login form.
    auto const page = http_get(t.port(), "/admin/history");
    CHECK((page.status) == (303));
    CHECK((page.header("Location")) == ("/login"));
}

TEST_CASE("history json returns filtered rows")
{
    HistoryTestSetup t;
    auto const session = login_as_admin(t.port(), t.dir);

    auto const all = http_get(t.port(), "/api/v1/history?from=2026-12-01T00:00:00Z&to=2026-12-03T00:00:00Z", session);
    REQUIRE((all.status) == (200));
    CHECK(all.content_type.find("application/json") != std::string::npos);
    CHECK(all.body.find("\"service_id\": \"web\"") != std::string::npos);
    CHECK(all.body.find("\"service_id\": \"api\"") != std::string::npos);
    CHECK(all.body.find("\"success\": false") != std::string::npos);
    // Newest first.
    CHECK(all.body.find("2026-12-03T00:00:00Z") < all.body.find("2026-12-01T00:00:00Z"));

    auto const web =
        http_get(t.port(), "/api/v1/history?service_id=web&from=2026-12-01T00:00:00Z&to=2026-12-03T00:00:00Z", session);
    REQUIRE((web.status) == (200));
    CHECK(web.body.find("\"service_id\": \"api\"") == std::string::npos);
    CHECK(web.body.find("\"service_id\": \"web\"") != std::string::npos);

    auto const limited =
        http_get(t.port(), "/api/v1/history?limit=1&from=2026-12-01T00:00:00Z&to=2026-12-03T00:00:00Z", session);
    REQUIRE((limited.status) == (200));
    CHECK(limited.body.find("2026-12-03T00:00:00Z") != std::string::npos);
    CHECK(limited.body.find("2026-12-02T00:00:00Z") == std::string::npos);
}

TEST_CASE("history rejects malformed timestamps and limits")
{
    HistoryTestSetup t;
    auto const session = login_as_admin(t.port(), t.dir);

    CHECK((http_get(t.port(), "/api/v1/history?from=yesterday", session).status) == (400));
    CHECK((http_get(t.port(), "/api/v1/history?to=2026-12-01", session).status) == (400));
    CHECK((http_get(t.port(), "/api/v1/history?limit=0", session).status) == (400));
    CHECK((http_get(t.port(), "/api/v1/history?limit=1001", session).status) == (400));
    CHECK((http_get(t.port(), "/api/v1/history?limit=abc", session).status) == (400));
}

TEST_CASE("history csv export quotes fields and defuses formulas")
{
    HistoryTestSetup t;
    auto const session = login_as_admin(t.port(), t.dir);

    auto const response =
        http_get(t.port(), "/api/v1/history.csv?from=2026-12-01T00:00:00Z&to=2026-12-03T00:00:00Z", session);
    REQUIRE((response.status) == (200));
    CHECK(response.content_type.find("text/csv") != std::string::npos);
    CHECK(response.header("Content-Disposition").find("attachment") != std::string::npos);

    auto const header = response.body.substr(0, response.body.find('\n'));
    CHECK(
        (header) ==
        ("\"service_id\",\"checked_at\",\"success\",\"status\",\"status_code\",\"latency_ms\",\"error_message\""));
    // Leading '=' is prefixed with an apostrophe so spreadsheets do not run it.
    CHECK(response.body.find("\"'=cmd|' /C calc'!A0\"") != std::string::npos);
}

TEST_CASE("admin history page renders sparklines and recent checks")
{
    HistoryTestSetup t;
    auto const session = login_as_admin(t.port(), t.dir);

    auto const page = http_get(t.port(), "/admin/history", session);
    REQUIRE((page.status) == (200));
    CHECK(page.body.find("<svg") != std::string::npos);
    CHECK(page.body.find("polyline") != std::string::npos);
    CHECK(page.body.find("Web") != std::string::npos);
    CHECK(page.body.find("2026-12-02T00:00:00Z") != std::string::npos);
}
