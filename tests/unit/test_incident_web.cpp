// Copyright 2026 Jens A. Koch.
// SPDX-License-Identifier: MIT
// This file is part of jakoch/pinghq.

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <memory>
#include <string>

#include <simdjson.h>

#include "core/config/Config.h"
#include "core/storage/Storage.h"
#include "core/web/WebServer.h"
#include "http_client.h"
#include "test_util.h"

namespace
{

    // Every test owns a fresh server and data directory, so the in-memory rate
    // buckets and the SQLite incident ids start from a known state.
    struct IncidentTestSetup
    {
            std::filesystem::path dir;
            Storage storage;
            std::shared_ptr<Service> service;
            Config cfg;
            WebServer server;

            IncidentTestSetup() : dir(unique_temp_dir()), service(std::make_shared<Service>()), server(storage)
            {
                service->id     = "web";
                service->name   = "Web";
                service->status = ServiceStatus::Up;
                storage.set_services({service});
                cfg.web.enabled = true;
                cfg.web.bind    = "127.0.0.1";
                cfg.web.port    = 0;
                cfg.data_dir    = dir.string();
                server.start(cfg);
            }

            uint16_t port() const
            {
                return server.port();
            }

            std::string create_body(std::string_view csrf, std::string_view rest)
            {
                return std::string(rest) + "&csrf=" + std::string(csrf);
            }
    };

} // namespace

TEST_CASE("incident endpoints require session and CSRF")
{
    IncidentTestSetup t;
    auto const port = t.port();

    CHECK((http_post(port, "/incident/create", "service_id=web&status=down&description=x").status) == (401));
    CHECK((http_post(port, "/incident/close?id=1", "").status) == (401));
    CHECK((http_get(port, "/incident/list").status) == (401));

    auto const session = login_as_admin(port, t.dir);
    auto const csrf    = csrf_of(session);
    REQUIRE_FALSE(csrf.empty());

    CHECK(
        (http_post(port, "/incident/create", "service_id=web&status=down&description=x&csrf=wrong", session).status) ==
        (403));
    CHECK((http_post(port, "/incident/create", "service_id=web&status=down&description=x", session).status) == (403));
    CHECK((http_post(port, "/incident/close?id=1", "csrf=wrong", session).status) == (403));

    auto created =
        http_post(port, "/incident/create", t.create_body(csrf, "service_id=web&status=down&description=x"), session);
    CHECK((created.status) == (200));
    CHECK((created.header("X-Content-Type-Options")) == ("nosniff"));
    CHECK(t.service->status == ServiceStatus::Down);

    auto list = http_get(port, "/incident/list", session);
    CHECK((list.status) == (200));
    CHECK((list.header("X-Content-Type-Options")) == ("nosniff"));
    CHECK(list.body.find("web") != std::string::npos);

    CHECK((http_post(port, "/incident/close?id=1", "csrf=" + csrf, session).status) == (200));
    CHECK(t.service->status == ServiceStatus::Up);
    t.server.stop();
}

TEST_CASE("public status routes stay public")
{
    IncidentTestSetup t;
    auto const port = t.port();
    (void)login_as_admin(port,
                         t.dir); // admin is provisioned; no cookie is sent below

    for (char const * path : {"/api/status", "/metrics", "/status.json", "/", "/status", "/status.html"}) {
        auto const r = http_get(port, path);
        CHECK((r.status) == (200));
    }

    auto const dashboard = http_get(port, "/");
    CHECK(dashboard.body.find("/incident/create") == std::string::npos);
    CHECK(dashboard.body.find("/incident/close") == std::string::npos);
    CHECK(dashboard.body.find("name=\"csrf\"") == std::string::npos);
    t.server.stop();
}

TEST_CASE("incident create validates input and rejects duplicates")
{
    IncidentTestSetup t;
    auto const port    = t.port();
    auto const session = login_as_admin(port, t.dir);
    auto const csrf    = csrf_of(session);
    REQUIRE_FALSE(csrf.empty());

    CHECK(
        (http_post(
             port, "/incident/create", t.create_body(csrf, "service_id=missing&status=down&description=x"), session)
             .status) == (400));
    CHECK(
        (http_post(port, "/incident/create", t.create_body(csrf, "service_id=web&status=bogus&description=x"), session)
             .status) == (400));
    CHECK(
        (http_post(
             port,
             "/incident/create",
             t.create_body(csrf, "service_id=web&status=down&description=" + std::string(2001, 'x')),
             session)
             .status) == (400));
    CHECK(
        (http_post(port, "/incident/create", t.create_body(csrf, "service_id=web&status=down&description=ok"), session)
             .status) == (200));
    CHECK(
        (http_post(
             port,
             "/incident/create",
             t.create_body(csrf, "service_id=web&status=maintenance&description=dup"),
             session)
             .status) == (409));
    CHECK(t.service->is_in_maintenance == false);
    t.server.stop();
}

TEST_CASE("incident close validates id and rejects unknown incidents")
{
    IncidentTestSetup t;
    auto const port    = t.port();
    auto const session = login_as_admin(port, t.dir);
    auto const csrf    = csrf_of(session);
    REQUIRE_FALSE(csrf.empty());

    for (char const * id : {"0", "-1", "abc", "1.5", "999999999999999999999"}) {
        CHECK((http_post(port, "/incident/close?id=" + std::string(id), "csrf=" + csrf, session).status) == (400));
    }
    CHECK((http_post(port, "/incident/close?id=999", "csrf=" + csrf, session).status) == (404));

    CHECK(
        (http_post(port, "/incident/create", t.create_body(csrf, "service_id=web&status=down&description=x"), session)
             .status) == (200));
    CHECK((http_post(port, "/incident/close?id=1", "", session).status) == (403));
    CHECK((http_post(port, "/incident/close?id=1", "csrf=" + csrf, session).status) == (200));
    CHECK((http_post(port, "/incident/close?id=1", "csrf=" + csrf, session).status) == (404));
    t.server.stop();
}

TEST_CASE("incident close rejects csrf supplied only in the query string")
{
    IncidentTestSetup t;
    auto const port    = t.port();
    auto const session = login_as_admin(port, t.dir);
    auto const csrf    = csrf_of(session);
    REQUIRE_FALSE(csrf.empty());

    CHECK(
        (http_post(port, "/incident/create", t.create_body(csrf, "service_id=web&status=down&description=x"), session)
             .status) == (200));

    // A valid token in the URL must not substitute for the hidden form field.
    std::string const query_url = "/incident/close?id=1&csrf=" + csrf;
    CHECK((http_post(port, query_url, "", session).status) == (403));
    CHECK((http_post(port, query_url, "csrf=wrong", session).status) == (403));

    // Both rejected attempts left the incident open.
    auto list = http_get(port, "/incident/list", session);
    CHECK((list.status) == (200));
    CHECK(list.body.find("\"closed_at\": null") != std::string::npos);

    // The dashboard flow (hidden id and csrf in the body) still succeeds.
    CHECK((http_post(port, "/incident/close?id=1", "id=1&csrf=" + csrf, session).status) == (200));
    CHECK(t.service->status == ServiceStatus::Up);
    t.server.stop();
}

TEST_CASE("authenticated dashboard renders escaped incidents and forms")
{
    IncidentTestSetup t;
    auto const port    = t.port();
    auto const session = login_as_admin(port, t.dir);
    auto const csrf    = csrf_of(session);
    REQUIRE_FALSE(csrf.empty());

    std::string const description = "<script>alert('x')</script> & \"quoted\"";
    CHECK(
        (http_post(
             port,
             "/incident/create",
             t.create_body(csrf, "service_id=web&status=maintenance&description=" + urlencode(description)),
             session)
             .status) == (200));

    for (char const * path : {"/", "/status", "/status.html"}) {
        auto const r = http_get(port, path, session);
        CHECK((r.status) == (200));
        CHECK(r.body.find("action=\"/incident/create\"") != std::string::npos);
        CHECK(r.body.find("action=\"/incident/close?id=1\"") != std::string::npos);
        CHECK(r.body.find("<script>alert") == std::string::npos);
        CHECK(r.body.find("&lt;script&gt;") != std::string::npos);
        CHECK(r.body.find("&amp;") != std::string::npos);
        CHECK(r.body.find("&quot;quoted&quot;") != std::string::npos);
    }

    auto const list = http_get(port, "/incident/list", session);
    CHECK((list.status) == (200));
    CHECK(list.body.find("&lt;script&gt;") == std::string::npos);
    CHECK(list.body.find("\\\"quoted\\\"") != std::string::npos);
    auto parser = simdjson::ondemand::parser{};
    auto padded = simdjson::padded_string(list.body);
    auto doc    = parser.iterate(padded);
    auto array  = doc.get_array();
    auto first  = array.at(0);
    CHECK((std::string_view(first["service_id"].get_string().value())) == ("web"));
    CHECK((std::string_view(first["status"].get_string().value())) == ("maintenance"));
    CHECK(std::string_view(first["description"].get_string().value()) == description);
    t.server.stop();
}

TEST_CASE("incident create is rate limited per client")
{
    IncidentTestSetup t;
    auto const port    = t.port();
    auto const session = login_as_admin(port, t.dir);
    auto const csrf    = csrf_of(session);
    REQUIRE_FALSE(csrf.empty());

    for (int i = 0; i < 30; ++i) {
        auto const r = http_post(
            port, "/incident/create", t.create_body(csrf, "service_id=web&status=bogus&description=x"), session);
        REQUIRE(r.status == 400);
    }
    CHECK(
        (http_post(port, "/incident/create", t.create_body(csrf, "service_id=web&status=down&description=x"), session)
             .status) == (403));
    t.server.stop();
}

TEST_CASE("incident list exposes flap timeline events")
{
    IncidentTestSetup t;
    auto const port = t.port();

    auto const session = login_as_admin(port, t.dir);
    auto const csrf    = csrf_of(session);
    REQUIRE_FALSE(csrf.empty());

    auto created =
        http_post(port, "/incident/create", t.create_body(csrf, "service_id=web&status=down&description=x"), session);
    REQUIRE(created.status == 200);

    t.server.record_flap_event("web", "flap_start", "unstable");

    auto list = http_get(port, "/incident/list", session);
    REQUIRE(list.status == 200);

    simdjson::ondemand::parser parser;
    auto doc      = parser.iterate(list.body);
    auto incident = doc.at(std::size_t{0});
    auto event    = incident["events"].at(std::size_t{0});
    CHECK((std::string_view(event["kind"].get_string().value())) == ("flap_start"));
    CHECK((std::string_view(event["message"].get_string().value())) == ("unstable"));
    CHECK_FALSE(std::string_view(event["created_at"].get_string().value()).empty());
    t.server.stop();
}

TEST_CASE("incident retention applies via web server")
{
    auto dir = unique_temp_dir();
    Storage storage;
    auto service    = std::make_shared<Service>();
    service->id     = "web";
    service->name   = "Web";
    service->status = ServiceStatus::Up;
    storage.set_services({service});
    Config cfg;
    cfg.web.enabled                        = true;
    cfg.web.bind                           = "127.0.0.1";
    cfg.web.port                           = 0;
    cfg.data_dir                           = dir.string();
    cfg.incidents.incident_retention_days  = 0; // cap only
    cfg.incidents.max_closed_incidents     = 1; // keep 1 closed
    cfg.incidents.cleanup_interval_seconds = 86400;
    WebServer server(storage);
    server.start(cfg);
    auto const port = server.port();

    auto const session = login_as_admin(port, dir);
    auto const csrf    = csrf_of(session);
    REQUIRE_FALSE(csrf.empty());

    REQUIRE(
        http_post(port, "/incident/create", "service_id=web&status=down&description=one&csrf=" + csrf, session)
            .status == 200);
    REQUIRE(http_post(port, "/incident/close?id=1", "csrf=" + csrf, session).status == 200);
    REQUIRE(
        http_post(port, "/incident/create", "service_id=web&status=down&description=two&csrf=" + csrf, session)
            .status == 200);
    REQUIRE(http_post(port, "/incident/close?id=2", "csrf=" + csrf, session).status == 200);

    auto list = http_get(port, "/incident/list", session);
    REQUIRE(list.status == 200);
    // max_closed_incidents=1: oldest closed rolled out
    CHECK(list.body.find("two") != std::string::npos);
    CHECK(list.body.find("one") == std::string::npos);
    server.stop();
}

TEST_CASE("incident close requires step-up verification")
{
    IncidentTestSetup t;
    auto const port    = t.port();
    auto const session = login_as_admin(port, t.dir, false);
    auto const csrf    = csrf_of(session);

    auto const created =
        http_post(port, "/incident/create", t.create_body(csrf, "service_id=web&status=down&description=x"), session);
    REQUIRE((created.status) == (200));

    // Without a recent re-verification the close is refused and the form shown.
    auto const denied = http_post(port, "/incident/close?id=1", "csrf=" + csrf, session);
    CHECK((denied.status) == (403));
    CHECK(denied.body.find("/admin/reverify") != std::string::npos);

    auto const verified = http_post(
        port, "/admin/reverify", "password=" + urlencode("a-very-long-new-password") + "&csrf=" + csrf, session);
    REQUIRE((verified.status) == (303));

    CHECK((http_post(port, "/incident/close?id=1", "csrf=" + csrf, session).status) == (200));
    t.server.stop();
}
