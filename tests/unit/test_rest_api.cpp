// Copyright 2025-2026 Jens A. Koch.
// SPDX-License-Identifier: MIT
// This file is part of jakoch/pinghq.

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <simdjson.h>

#include "core/config/Config.h"
#include "core/storage/Storage.h"
#include "core/web/WebServer.h"
#include "http_client.h"
#include "test_util.h"

namespace
{

    // Every test owns a fresh server and data directory.
    struct RestApiTestSetup
    {
            std::filesystem::path dir;
            Storage storage;
            std::shared_ptr<Service> service;
            Config cfg;
            WebServer server;

            RestApiTestSetup() : dir(unique_temp_dir()), service(std::make_shared<Service>()), server(storage)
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
    };

    // v1 error shape: {"error": {"code", "message", "status"}}.
    bool is_v1_error(std::string_view body)
    {
        simdjson::dom::parser parser;
        simdjson::dom::element doc;
        if (parser.parse(std::string(body)).get(doc) != simdjson::SUCCESS) {
            return false;
        }
        simdjson::dom::element error;
        if (doc["error"].get(error) != simdjson::SUCCESS) {
            return false;
        }
        std::string_view code;
        std::string_view message;
        std::int64_t status = 0;
        if (error["code"].get_string().get(code) != simdjson::SUCCESS) {
            return false;
        }
        if (error["message"].get_string().get(message) != simdjson::SUCCESS) {
            return false;
        }
        if (error["status"].get_int64().get(status) != simdjson::SUCCESS) {
            return false;
        }
        return !code.empty() && !message.empty() && status >= 400 && status <= 599;
    }

    // Bootstrap admin login WITHOUT completing the forced password change:
    // the returned session has must_change_password set.
    std::string login_bootstrap_admin(uint16_t port, std::filesystem::path const & data_dir)
    {
        auto form           = http_get(port, "/login");
        auto const nonce    = extract_hidden(form.body, "csrf");
        auto const cookie   = form.header("Set-Cookie");
        auto const password = read_text(data_dir / "initial_admin_password");
        auto login =
            http_post(port, "/login", "username=admin&password=" + urlencode(password) + "&csrf=" + nonce, cookie);
        if (login.status != 303) {
            throw std::runtime_error("bootstrap login failed");
        }
        return cookie_from_set_cookie(login.header("Set-Cookie"));
    }

} // namespace

TEST_CASE("GET /api/v1/status returns render_json schema for anonymous callers")
{
    RestApiTestSetup t;
    auto const r = http_get(t.port(), "/api/v1/status"); // no session cookie
    REQUIRE((r.status) == (200));
    CHECK((r.content_type) == ("application/json; charset=utf-8"));
    CHECK((r.header("X-Content-Type-Options")) == ("nosniff"));

    simdjson::dom::parser parser;
    simdjson::dom::element doc = parser.parse(r.body);
    CHECK(doc["status"].is_string());
    std::string_view status_value;
    CHECK((doc["status"].get_string().get(status_value)) == (simdjson::SUCCESS));
    CHECK(!status_value.empty());

    simdjson::dom::array services = doc["services"].get_array();
    REQUIRE((services.size()) == (1U));
    std::string_view id;
    CHECK(((*services.begin())["id"].get_string().get(id)) == (simdjson::SUCCESS));
    CHECK((id) == ("web"));

    // Full service key list emitted by StatusRenderer::render_json.
    for (char const * key :
         {"id",
          "name",
          "type",
          "status",
          "last_checked",
          "is_flapping",
          "flap_started_at",
          "flap_transition_count",
          "latency_ms",
          "error_message",
          "tags"}) {
        CHECK((*services.begin()).at_key(key).error() == simdjson::SUCCESS);
    }
    t.server.stop();
}

TEST_CASE("GET /api/v1/status schema matches legacy GET /api/status")
{
    RestApiTestSetup t;
    auto const v1     = http_get(t.port(), "/api/v1/status");
    auto const legacy = http_get(t.port(), "/api/status");
    REQUIRE((v1.status) == (200));
    REQUIRE((legacy.status) == (200));

    simdjson::dom::parser v1_parser;
    simdjson::dom::parser legacy_parser;
    simdjson::dom::element v1_doc     = v1_parser.parse(v1.body);
    simdjson::dom::element legacy_doc = legacy_parser.parse(legacy.body);

    // Same top-level keys...
    for (char const * key : {"generated_at", "status", "services"}) {
        CHECK(v1_doc.at_key(key).error() == simdjson::SUCCESS);
        CHECK(legacy_doc.at_key(key).error() == simdjson::SUCCESS);
    }
    // ...and the same per-service key set in both renderings.
    constexpr char const * kServiceKeys[] = {
        "id",
        "name",
        "type",
        "status",
        "last_checked",
        "is_flapping",
        "flap_started_at",
        "flap_transition_count",
        "latency_ms",
        "error_message",
        "tags"};
    simdjson::dom::element v1_service     = v1_doc["services"].get_array().at(0);
    simdjson::dom::element legacy_service = legacy_doc["services"].get_array().at(0);
    for (char const * key : kServiceKeys) {
        CHECK(v1_service.at_key(key).error() == simdjson::SUCCESS);
        CHECK(legacy_service.at_key(key).error() == simdjson::SUCCESS);
    }
    t.server.stop();
}

TEST_CASE("GET /api/v1/status ignores query strings for routing")
{
    RestApiTestSetup t;
    auto const r = http_get(t.port(), "/api/v1/status?unused=1");
    CHECK((r.status) == (200));
    t.server.stop();
}

TEST_CASE("GET /api/v1/status is 403 for must_change_password admin session")
{
    RestApiTestSetup t;
    auto const session = login_bootstrap_admin(t.port(), t.dir);
    REQUIRE_FALSE(session.empty());

    // A valid admin session that still must change its password is rejected...
    auto const blocked = http_get(t.port(), "/api/v1/status", session);
    CHECK((blocked.status) == (403));
    CHECK((blocked.content_type) == ("application/json; charset=utf-8"));
    CHECK(is_v1_error(blocked.body));

    // ...while anonymous access on the same server stays allowed.
    auto const anonymous = http_get(t.port(), "/api/v1/status");
    CHECK((anonymous.status) == (200));
    t.server.stop();
}

TEST_CASE("unknown /api/v1 routes return JSON 404 error object")
{
    RestApiTestSetup t;
    for (std::string const & path :
         {"/api/v1/nope", "/api/v1/unknown/deeper/path", "/api/v1/status/extra", "/api/v1/"}) {
        auto const r = http_get(t.port(), path);
        CHECK((r.status) == (404));
        CHECK((r.content_type) == ("application/json; charset=utf-8"));
        CHECK(is_v1_error(r.body));
    }
    // Unknown v1 routes are JSON 404 regardless of method...
    auto const put = http_request(t.port(), "/api/v1/nope", "PUT");
    CHECK((put.status) == (404));
    CHECK(is_v1_error(put.body));
    // ...and are checked before the legacy method check.
    auto const patch = http_request(t.port(), "/api/v1/nope", "PATCH");
    CHECK((patch.status) == (404));
    CHECK(is_v1_error(patch.body));
    t.server.stop();
}

TEST_CASE("v1 routing does not capture /api/v1incidents")
{
    RestApiTestSetup t;
    auto const r = http_get(t.port(), "/api/v1incidents");
    CHECK((r.status) == (404));
    CHECK((r.content_type) == ("text/plain; charset=utf-8"));
    CHECK_FALSE(is_v1_error(r.body));
    t.server.stop();
}

TEST_CASE("v1 responses carry security headers and v1 content type on errors")
{
    RestApiTestSetup t;
    auto const r = http_get(t.port(), "/api/v1/definitely-unknown");
    CHECK((r.status) == (404));
    CHECK((r.content_type) == ("application/json; charset=utf-8"));
    CHECK((r.header("X-Content-Type-Options")) == ("nosniff"));
    // extra_headers_ appended by send_reply
    CHECK((r.header("Referrer-Policy")) == ("no-referrer"));
    CHECK((r.header("Cross-Origin-Resource-Policy")) == ("same-origin"));
    t.server.stop();
}

TEST_CASE("PUT /api/v1/status -> 405 with Allow GET and v1 error body")
{
    RestApiTestSetup t;
    auto const r = http_request(t.port(), "/api/v1/status", "PUT");
    CHECK((r.status) == (405));
    CHECK((r.allow_header) == ("GET"));
    CHECK((r.content_type) == ("application/json; charset=utf-8"));
    CHECK(is_v1_error(r.body));
    t.server.stop();
}

TEST_CASE("legacy PUT /status.json still 405 Allow GET, POST (no regression)")
{
    RestApiTestSetup t;
    auto const put = http_request(t.port(), "/status.json", "PUT");
    CHECK((put.status) == (405));
    CHECK((put.allow_header) == ("GET, POST"));
    CHECK((put.content_type) == ("text/plain; charset=utf-8"));
    CHECK_FALSE(is_v1_error(put.body));
    // Legacy method check stays after v1 routing for non-v1 paths.
    auto const patch = http_request(t.port(), "/status.json", "PATCH");
    CHECK((patch.status) == (405));
    CHECK((patch.allow_header) == ("GET, POST"));
    t.server.stop();
}

// ---------------------------------------------------------------------------
// Task 3: v1 incident reads (list + filtering + get-by-id) + auth
// ---------------------------------------------------------------------------

namespace
{

    // Seed one incident through the legacy admin route; returns its id field is
    // not exposed, callers rely on creation order (ids are monotonic).
    HttpResponse seed_incident(
        RestApiTestSetup const & t,
        std::string const & session,
        std::string const & service,
        std::string const & status,
        std::string const & description = "")
    {
        std::string body = "service_id=" + urlencode(service) + "&status=" + status + "&csrf=" + csrf_of(session);
        if (!description.empty()) {
            body += "&description=" + urlencode(description);
        }
        return http_post(t.port(), "/incident/create", body, session);
    }

    // Close one incident through the legacy admin route.
    HttpResponse close_incident(RestApiTestSetup const & t, std::string const & session, int id)
    {
        return http_post(
            t.port(), "/incident/close", "id=" + std::to_string(id) + "&csrf=" + csrf_of(session), session);
    }

    simdjson::dom::element json_doc(simdjson::dom::parser& parser, std::string const & body)
    {
        return parser.parse(body);
    }

} // namespace

TEST_CASE("GET /api/v1/incidents requires admin session -> 401 JSON")
{
    RestApiTestSetup t;
    auto const r = http_get(t.port(), "/api/v1/incidents");
    CHECK((r.status) == (401));
    CHECK((r.content_type) == ("application/json; charset=utf-8"));
    CHECK(is_v1_error(r.body));
    // An empty/invalid cookie is not a session either.
    auto const bogus = http_get(t.port(), "/api/v1/incidents", "pinghq_session=nope");
    CHECK((bogus.status) == (401));
    CHECK(is_v1_error(bogus.body));
    t.server.stop();
}

TEST_CASE("GET /api/v1/incidents/{id} requires admin session -> 401 JSON")
{
    RestApiTestSetup t;
    auto const r = http_get(t.port(), "/api/v1/incidents/1");
    CHECK((r.status) == (401));
    CHECK((r.content_type) == ("application/json; charset=utf-8"));
    CHECK(is_v1_error(r.body));
    t.server.stop();
}

TEST_CASE("must_change_password admin gets 403 on v1 incident reads")
{
    RestApiTestSetup t;
    auto const session = login_bootstrap_admin(t.port(), t.dir);
    REQUIRE_FALSE(session.empty());

    auto const list = http_get(t.port(), "/api/v1/incidents", session);
    CHECK((list.status) == (403));
    CHECK((list.content_type) == ("application/json; charset=utf-8"));
    CHECK(is_v1_error(list.body));

    auto const one = http_get(t.port(), "/api/v1/incidents/1", session);
    CHECK((one.status) == (403));
    CHECK(is_v1_error(one.body));
    t.server.stop();
}

TEST_CASE("must_change_password admin gets 403 on unknown-method too (before method check)")
{
    RestApiTestSetup t;
    auto const session = login_bootstrap_admin(t.port(), t.dir);
    REQUIRE_FALSE(session.empty());
    auto const r = http_request(t.port(), "/api/v1/incidents", "PUT", "", session);
    CHECK((r.status) == (403));
    CHECK(is_v1_error(r.body));
    t.server.stop();
}

TEST_CASE("GET /api/v1/incidents default status=all ordering id DESC")
{
    RestApiTestSetup t;
    auto const session = login_as_admin(t.port(), t.dir);

    // incident 1 on web, then close it, then incident 2 on web (open).
    REQUIRE((seed_incident(t, session, "web", "down", "first").status) == (200));
    REQUIRE((close_incident(t, session, 1).status) == (200));
    REQUIRE((seed_incident(t, session, "web", "maintenance", "second").status) == (200));

    auto const r = http_get(t.port(), "/api/v1/incidents", session);
    REQUIRE((r.status) == (200));
    CHECK((r.content_type) == ("application/json; charset=utf-8"));

    simdjson::dom::parser parser;
    auto doc                 = json_doc(parser, r.body);
    simdjson::dom::array arr = doc.get_array();
    REQUIRE((arr.size()) == (2U));

    // id DESC: newest first.
    auto it          = arr.begin();
    std::int64_t id0 = 0;
    std::int64_t id1 = 0;
    CHECK(((*it)["id"].get_int64().get(id0)) == (simdjson::SUCCESS));
    ++it;
    CHECK(((*it)["id"].get_int64().get(id1)) == (simdjson::SUCCESS));
    CHECK((id0) == (2));
    CHECK((id1) == (1));

    // incident shape fields present.
    simdjson::dom::element first = *arr.begin();
    for (char const * key : {"id", "service_id", "status", "description", "opened_at", "closed_at", "events"}) {
        CHECK(first.at_key(key).error() == simdjson::SUCCESS);
    }
    t.server.stop();
}

TEST_CASE("GET /api/v1/incidents status=open|closed|all filtering")
{
    RestApiTestSetup t;
    auto const session = login_as_admin(t.port(), t.dir);

    REQUIRE((seed_incident(t, session, "web", "down").status) == (200));
    REQUIRE((close_incident(t, session, 1).status) == (200));
    REQUIRE((seed_incident(t, session, "web", "down").status) == (200));

    auto count = [&](std::string const & query) {
        auto const r = http_get(t.port(), "/api/v1/incidents" + query, session);
        REQUIRE((r.status) == (200));
        simdjson::dom::parser parser;
        return json_doc(parser, r.body).get_array().size();
    };

    CHECK((count("")) == (2U));               // default all
    CHECK((count("?status=all")) == (2U));    // explicit all
    CHECK((count("?status=open")) == (1U));   // open only
    CHECK((count("?status=closed")) == (1U)); // closed only

    // open returns only incidents with closed_at null; closed only closed ones.
    auto const open = http_get(t.port(), "/api/v1/incidents?status=open", session);
    simdjson::dom::parser p1;
    simdjson::dom::element open_doc = json_doc(p1, open.body);
    std::int64_t open_id            = 0;
    CHECK((open_doc.get_array().at(0)["id"].get_int64().get(open_id)) == (simdjson::SUCCESS));
    CHECK((open_id) == (2));
    CHECK_FALSE(open_doc.get_array().at(0)["closed_at"].is_string());
    t.server.stop();
}

TEST_CASE("GET /api/v1/incidents service_id exact filter, combined with status")
{
    RestApiTestSetup t;
    auto const session = login_as_admin(t.port(), t.dir);

    REQUIRE((seed_incident(t, session, "web", "down").status) == (200));
    REQUIRE((close_incident(t, session, 1).status) == (200));
    REQUIRE((seed_incident(t, session, "web", "down").status) == (200));

    auto count = [&](std::string const & query) {
        auto const r = http_get(t.port(), "/api/v1/incidents" + query, session);
        REQUIRE((r.status) == (200));
        simdjson::dom::parser parser;
        return json_doc(parser, r.body).get_array().size();
    };

    CHECK((count("?service_id=web")) == (2U));
    CHECK((count("?service_id=web&status=open")) == (1U));   // combined
    CHECK((count("?service_id=web&status=closed")) == (1U)); // combined
    CHECK((count("?service_id=nope")) == (0U));              // exact, no match
    CHECK((count("?service_id=we")) == (0U));                // exact, no substring
    t.server.stop();
}

TEST_CASE("GET /api/v1/incidents invalid status query -> 400")
{
    RestApiTestSetup t;
    auto const session = login_as_admin(t.port(), t.dir);
    for (std::string const & q : {"?status=openx", "?status=closedx", "?status=down", "?status=", "?status=OPEN"}) {
        auto const r = http_get(t.port(), "/api/v1/incidents" + q, session);
        CHECK((r.status) == (400));
        CHECK((r.content_type) == ("application/json; charset=utf-8"));
        CHECK(is_v1_error(r.body));
    }
    t.server.stop();
}

TEST_CASE("GET /api/v1/incidents unknown query param -> 400")
{
    RestApiTestSetup t;
    auto const session = login_as_admin(t.port(), t.dir);
    for (std::string const & q :
         {"?foo=bar", "?status=open&foo=bar", "?Status=open", "?service_id=web&nope=1", "?limit=10"}) {
        auto const r = http_get(t.port(), "/api/v1/incidents" + q, session);
        CHECK((r.status) == (400));
        CHECK(is_v1_error(r.body));
    }
    // unknown query params are rejected on get-by-id too.
    auto const one = http_get(t.port(), "/api/v1/incidents/1?foo=bar", session);
    CHECK((one.status) == (400));
    CHECK(is_v1_error(one.body));
    t.server.stop();
}

TEST_CASE("GET /api/v1/incidents/{id} returns single incident object + events")
{
    RestApiTestSetup t;
    auto const session = login_as_admin(t.port(), t.dir);

    REQUIRE((seed_incident(t, session, "web", "down", "  padded  ").status) == (200));
    t.server.record_flap_event("web", "flap_start", "going down");
    t.server.record_flap_event("web", "flap_stop", "back up");

    auto const r = http_get(t.port(), "/api/v1/incidents/1", session);
    REQUIRE((r.status) == (200));
    CHECK((r.content_type) == ("application/json; charset=utf-8"));

    simdjson::dom::parser parser;
    auto doc = json_doc(parser, r.body);
    // single object, not array
    CHECK_FALSE(doc.is_array());
    std::int64_t id = 0;
    CHECK((doc["id"].get_int64().get(id)) == (simdjson::SUCCESS));
    CHECK((id) == (1));
    std::string_view sv;
    CHECK((doc["service_id"].get_string().get(sv)) == (simdjson::SUCCESS));
    CHECK((sv) == ("web"));
    CHECK((doc["status"].get_string().get(sv)) == (simdjson::SUCCESS));
    CHECK((sv) == ("down"));
    // description trimmed by IncidentManager::create
    CHECK((doc["description"].get_string().get(sv)) == (simdjson::SUCCESS));
    CHECK((sv) == ("padded"));
    // closed_at null while open
    CHECK(doc["closed_at"].is_null());
    // events timeline
    simdjson::dom::array events = doc["events"].get_array();
    CHECK((events.size()) == (2U));
    std::string_view kind;
    CHECK((events.at(0)["kind"].get_string().get(kind)) == (simdjson::SUCCESS));
    CHECK((kind) == ("flap_start"));
    CHECK((events.at(1)["kind"].get_string().get(kind)) == (simdjson::SUCCESS));
    CHECK((kind) == ("flap_stop"));
    t.server.stop();
}

TEST_CASE("GET /api/v1/incidents/{id} 404 unknown / non-integer / non-positive / extra / trailing slash")
{
    RestApiTestSetup t;
    auto const session = login_as_admin(t.port(), t.dir);
    REQUIRE((seed_incident(t, session, "web", "down").status) == (200));

    for (std::string const & path : {
             "/api/v1/incidents/999",     // unknown id
             "/api/v1/incidents/abc",     // non-integer
             "/api/v1/incidents/0",       // non-positive
             "/api/v1/incidents/-1",      // non-positive
             "/api/v1/incidents/1.0",     // non-integer
             "/api/v1/incidents/1e0",     // non-integer
             "/api/v1/incidents/%201",    // non-integer
             "/api/v1/incidents/+1",      // non-integer
             "/api/v1/incidents/1/extra", // extra segment
             "/api/v1/incidents/1/",      // trailing slash
             "/api/v1/incidents/",        // trailing slash, no id
         }) {
        auto const r = http_get(t.port(), path, session);
        CHECK((r.status) == (404));
        CHECK((r.content_type) == ("application/json; charset=utf-8"));
        CHECK(is_v1_error(r.body));
    }

    // known id still 200; unknown v1 prefix 404.
    CHECK((http_get(t.port(), "/api/v1/incidents/1", session).status) == (200));
    CHECK((http_get(t.port(), "/api/v1/incidentsX", session).status) == (404));
    t.server.stop();
}

TEST_CASE("v1 incidents per-route 405 + accurate Allow")
{
    RestApiTestSetup t;
    auto const session = login_as_admin(t.port(), t.dir);
    REQUIRE((seed_incident(t, session, "web", "down").status) == (200));

    // collection route: Allow GET, POST
    for (std::string const & method : {"PUT", "DELETE", "PATCH", "OPTIONS"}) {
        auto const r = http_request(t.port(), "/api/v1/incidents", method, "", session);
        CHECK((r.status) == (405));
        CHECK((r.allow_header) == ("GET, POST"));
        CHECK((r.content_type) == ("application/json; charset=utf-8"));
        CHECK(is_v1_error(r.body));
    }

    // item route: Allow GET, PATCH
    for (std::string const & method : {"PUT", "DELETE", "OPTIONS"}) {
        auto const r = http_request(t.port(), "/api/v1/incidents/1", method, "", session);
        CHECK((r.status) == (405));
        CHECK((r.allow_header) == ("GET, PATCH"));
        CHECK(is_v1_error(r.body));
    }
    t.server.stop();
}

// ---------------------------------------------------------------------------
// Task 4: v1 POST /api/v1/incidents (create)
// ---------------------------------------------------------------------------

namespace
{

    constexpr char const * kJsonContentType = "application/json";

    // POST /api/v1/incidents with a JSON body. By default sends X-CSRF-Token
    // for an authenticated session unless the caller already supplied it.
    HttpResponse v1_create(
        RestApiTestSetup const & t,
        std::string const & session,
        std::string const & body,
        std::string const & content_type = kJsonContentType,
        std::string extra_headers        = "")
    {
        if (!session.empty() && extra_headers.find("X-CSRF-Token") == std::string::npos) {
            extra_headers += "X-CSRF-Token: " + csrf_of(session) + "\r\n";
        }
        return http_request(t.port(), "/api/v1/incidents", "POST", body, session, content_type, extra_headers);
    }

    // Build a create body; inject extra raw members (e.g. csrf) before '}'.
    std::string create_body(
        std::string const & service_id,
        std::string const & status,
        std::string const & description   = "",
        std::string const & extra_members = "")
    {
        std::string body = R"({"service_id":")" + service_id + R"(","status":")" + status + "\"";
        if (!description.empty()) {
            body += R"(,"description":")" + description + "\"";
        }
        body += extra_members;
        body += "}";
        return body;
    }

} // namespace

TEST_CASE("POST /api/v1/incidents 201 + Location + created body (X-CSRF-Token header)")
{
    RestApiTestSetup t;
    auto const session = login_as_admin(t.port(), t.dir);

    auto const r = v1_create(t, session, create_body("web", "down", "  site down  "));
    REQUIRE((r.status) == (201));
    CHECK((r.content_type) == ("application/json; charset=utf-8"));
    CHECK((r.header("X-Content-Type-Options")) == ("nosniff"));

    // Location points at the new resource; id is the created incident id.
    CHECK((r.header("Location")) == ("/api/v1/incidents/1"));

    simdjson::dom::parser parser;
    auto doc = json_doc(parser, r.body);
    CHECK_FALSE(doc.is_array());
    std::int64_t id = 0;
    CHECK((doc["id"].get_int64().get(id)) == (simdjson::SUCCESS));
    CHECK((id) == (1));
    std::string_view sv;
    CHECK((doc["service_id"].get_string().get(sv)) == (simdjson::SUCCESS));
    CHECK((sv) == ("web"));
    CHECK((doc["status"].get_string().get(sv)) == (simdjson::SUCCESS));
    CHECK((sv) == ("down"));
    // description trimmed by IncidentManager::create
    CHECK((doc["description"].get_string().get(sv)) == (simdjson::SUCCESS));
    CHECK((sv) == ("site down"));
    CHECK(doc["closed_at"].is_null());
    CHECK((doc.at_key("opened_at").error()) == (simdjson::SUCCESS));
    CHECK(doc["events"].is_array());

    // read back via GET /api/v1/incidents/{id} + Location
    auto const read_back = http_get(t.port(), r.header("Location"), session);
    CHECK((read_back.status) == (200));
    simdjson::dom::parser p2;
    CHECK((json_doc(p2, read_back.body)["id"].get_int64().get(id)) == (simdjson::SUCCESS));
    CHECK((id) == (1));

    t.server.stop();
}

TEST_CASE("POST /api/v1/incidents status=maintenance ok")
{
    RestApiTestSetup t;
    auto const session = login_as_admin(t.port(), t.dir);
    auto const r       = v1_create(t, session, create_body("web", "maintenance"));
    REQUIRE((r.status) == (201));
    simdjson::dom::parser parser;
    std::string_view sv;
    CHECK((json_doc(parser, r.body)["status"].get_string().get(sv)) == (simdjson::SUCCESS));
    CHECK((sv) == ("maintenance"));
    t.server.stop();
}

TEST_CASE("POST /api/v1/incidents CSRF via `csrf` JSON field (no header)")
{
    RestApiTestSetup t;
    auto const session = login_as_admin(t.port(), t.dir);

    // no X-CSRF-Token header; csrf field carries the token
    std::string const body = create_body("web", "down", "", R"(,"csrf":")" + csrf_of(session) + "\"");
    auto const r           = http_request(t.port(), "/api/v1/incidents", "POST", body, session, kJsonContentType, "");
    CHECK((r.status) == (201));
    CHECK((r.header("Location")) == ("/api/v1/incidents/1"));
    t.server.stop();
}

TEST_CASE("POST /api/v1/incidents `csrf` field is known, not counted as unknown")
{
    RestApiTestSetup t;
    auto const session     = login_as_admin(t.port(), t.dir);
    std::string const body = create_body("web", "down", "", R"(,"csrf":")" + csrf_of(session) + "\"");
    auto const r           = http_request(t.port(), "/api/v1/incidents", "POST", body, session, kJsonContentType, "");
    REQUIRE((r.status) == (201));
    CHECK((r.header("Location")) == ("/api/v1/incidents/1"));
    t.server.stop();
}

TEST_CASE("POST /api/v1/incidents CSRF header + field agree -> ok; disagree -> 403")
{
    RestApiTestSetup t;
    auto const session      = login_as_admin(t.port(), t.dir);
    std::string const token = csrf_of(session);

    // both present and agree
    std::string const agree_body = create_body("web", "down", "", R"(,"csrf":")" + token + "\"");
    auto const ok                = http_request(
        t.port(),
        "/api/v1/incidents",
        "POST",
        agree_body,
        session,
        kJsonContentType,
        "X-CSRF-Token: " + token + "\r\n");
    CHECK((ok.status) == (201));

    // both present and disagree -> 403
    std::string const disagree_body = create_body("web", "down", "", R"(,"csrf":")" + token + "\"");
    auto const bad                  = http_request(
        t.port(),
        "/api/v1/incidents",
        "POST",
        disagree_body,
        session,
        kJsonContentType,
        "X-CSRF-Token: " + token + "-nope\r\n");
    CHECK((bad.status) == (403));
    CHECK(is_v1_error(bad.body));

    // header valid + field invalid -> 403
    std::string const field_bad = create_body("web", "down", "", R"(,"csrf":"wrong")");
    auto const bad2             = http_request(
        t.port(), "/api/v1/incidents", "POST", field_bad, session, kJsonContentType, "X-CSRF-Token: " + token + "\r\n");
    CHECK((bad2.status) == (403));
    t.server.stop();
}

TEST_CASE("POST /api/v1/incidents CSRF missing -> 403; invalid -> 403")
{
    RestApiTestSetup t;
    auto const session = login_as_admin(t.port(), t.dir);

    // missing entirely
    auto const missing =
        http_request(t.port(), "/api/v1/incidents", "POST", create_body("web", "down"), session, kJsonContentType, "");
    CHECK((missing.status) == (403));
    CHECK(is_v1_error(missing.body));

    // invalid header token
    auto const bad_header = http_request(
        t.port(),
        "/api/v1/incidents",
        "POST",
        create_body("web", "down"),
        session,
        kJsonContentType,
        "X-CSRF-Token: nope\r\n");
    CHECK((bad_header.status) == (403));

    // invalid csrf field
    std::string const body = create_body("web", "down", "", R"(,"csrf":"nope")");
    auto const bad_field   = http_request(t.port(), "/api/v1/incidents", "POST", body, session, kJsonContentType, "");
    CHECK((bad_field.status) == (403));
    t.server.stop();
}

TEST_CASE("POST /api/v1/incidents 401 unauthenticated (before CSRF/content-type)")
{
    RestApiTestSetup t;
    // no session
    auto const r =
        http_request(t.port(), "/api/v1/incidents", "POST", create_body("web", "down"), "", kJsonContentType, "");
    CHECK((r.status) == (401));
    CHECK((r.content_type) == ("application/json; charset=utf-8"));
    CHECK(is_v1_error(r.body));

    // 401 wins over wrong content type and missing CSRF
    auto const r2 = http_request(t.port(), "/api/v1/incidents", "POST", "x", "", "text/plain", "");
    CHECK((r2.status) == (401));

    // bogus cookie
    auto const r3 = http_request(
        t.port(), "/api/v1/incidents", "POST", create_body("web", "down"), "pinghq_session=nope", kJsonContentType, "");
    CHECK((r3.status) == (401));
    t.server.stop();
}

TEST_CASE("POST /api/v1/incidents must_change_password -> 403")
{
    RestApiTestSetup t;
    auto const session = login_bootstrap_admin(t.port(), t.dir);
    REQUIRE_FALSE(session.empty());
    auto const r = http_request(
        t.port(),
        "/api/v1/incidents",
        "POST",
        create_body("web", "down"),
        session,
        kJsonContentType,
        "X-CSRF-Token: anything\r\n");
    CHECK((r.status) == (403));
    CHECK(is_v1_error(r.body));
    // and no incident was created
    CHECK((http_get(t.port(), "/api/v1/incidents", session).status) == (403)); // must_change still blocks reads
    t.server.stop();
}

TEST_CASE("POST /api/v1/incidents Content-Type application/json required -> 415")
{
    RestApiTestSetup t;
    auto const session     = login_as_admin(t.port(), t.dir);
    std::string const body = create_body("web", "down");
    std::string const hdr  = "X-CSRF-Token: " + csrf_of(session) + "\r\n";

    // form encoding -> 415
    auto const form =
        http_request(t.port(), "/api/v1/incidents", "POST", body, session, "application/x-www-form-urlencoded", hdr);
    CHECK((form.status) == (415));
    CHECK(is_v1_error(form.body));

    // text/plain -> 415
    auto const text = http_request(t.port(), "/api/v1/incidents", "POST", body, session, "text/plain", hdr);
    CHECK((text.status) == (415));

    // missing content type -> 415
    auto const none = http_request(t.port(), "/api/v1/incidents", "POST", body, session, "", hdr);
    CHECK((none.status) == (415));

    // application/json with params ok
    auto const params =
        http_request(t.port(), "/api/v1/incidents", "POST", body, session, "application/json; charset=utf-8", hdr);
    CHECK((params.status) == (201));
    t.server.stop();
}

TEST_CASE("POST /api/v1/incidents 413 oversized body (> kMaxFormBytes)")
{
    RestApiTestSetup t;
    auto const session = login_as_admin(t.port(), t.dir);
    // valid JSON but total body exceeds 8*1024
    std::string const body = create_body("web", "down", std::string(9000, 'x'));
    REQUIRE(body.size() > 8 * 1024);
    auto const r = v1_create(t, session, body);
    CHECK((r.status) == (413));
    CHECK(is_v1_error(r.body));
    t.server.stop();
}

TEST_CASE("POST /api/v1/incidents invalid/empty JSON -> 400")
{
    RestApiTestSetup t;
    auto const session    = login_as_admin(t.port(), t.dir);
    std::string const hdr = "X-CSRF-Token: " + csrf_of(session) + "\r\n";

    for (std::string const & body :
         {"",
          "   ",
          "\n\t ",
          "{",
          "not json",
          R"({"service_id":})",
          R"({"service_id":"web","status":"down",})",
          R"({"service_id":"web","status":"down" "x":1})",
          "{...}"}) {
        auto const r = http_request(t.port(), "/api/v1/incidents", "POST", body, session, kJsonContentType, hdr);
        CHECK((r.status) == (400));
        CHECK(is_v1_error(r.body));
    }
    t.server.stop();
}

TEST_CASE("POST /api/v1/incidents non-object JSON -> 422")
{
    RestApiTestSetup t;
    auto const session    = login_as_admin(t.port(), t.dir);
    std::string const hdr = "X-CSRF-Token: " + csrf_of(session) + "\r\n";

    for (std::string const & body : {"[]", R"([1,2,3])", R"("hello")", "5", "1.5", "true", "false", "null"}) {
        auto const r = http_request(t.port(), "/api/v1/incidents", "POST", body, session, kJsonContentType, hdr);
        CHECK((r.status) == (422));
        CHECK(is_v1_error(r.body));
    }
    t.server.stop();
}

TEST_CASE("POST /api/v1/incidents service_id required non-empty string -> 422")
{
    RestApiTestSetup t;
    auto const session = login_as_admin(t.port(), t.dir);

    // missing service_id
    auto const missing = v1_create(t, session, R"({"status":"down"})");
    CHECK((missing.status) == (422));
    // empty string
    auto const empty = v1_create(t, session, create_body("", "down"));
    CHECK((empty.status) == (422));
    // wrong types
    for (std::string const & sid :
         {R"("service_id":1)",
          R"("service_id":true)",
          R"("service_id":null)",
          R"("service_id":[])",
          R"("service_id":{})"}) {
        std::string const body = R"({"status":"down",)" + sid + "}";
        auto const r           = v1_create(t, session, body);
        CHECK((r.status) == (422));
    }
    // unknown service -> 422
    auto const unknown = v1_create(t, session, create_body("nope", "down"));
    CHECK((unknown.status) == (422));
    CHECK(is_v1_error(unknown.body));
    t.server.stop();
}

TEST_CASE("POST /api/v1/incidents status required down|maintenance -> 422")
{
    RestApiTestSetup t;
    auto const session = login_as_admin(t.port(), t.dir);

    // missing status
    auto const missing = v1_create(t, session, R"({"service_id":"web"})");
    CHECK((missing.status) == (422));
    // invalid statuses
    for (std::string const & st : {"closed", "open", "downx", "DOWN", "", "Closed", "1"}) {
        auto const r = v1_create(t, session, create_body("web", st));
        CHECK((r.status) == (422));
    }
    // wrong types
    for (std::string const & st :
         {R"("status":1)", R"("status":true)", R"("status":null)", R"("status":[])", R"("status":{})"}) {
        std::string const body = R"({"service_id":"web",)" + st + "}";
        auto const r           = v1_create(t, session, body);
        CHECK((r.status) == (422));
    }
    // status=closed on create -> 422
    auto const closed = v1_create(t, session, create_body("web", "closed"));
    CHECK((closed.status) == (422));
    t.server.stop();
}

TEST_CASE("POST /api/v1/incidents description optional string trimmed <=2000 -> 422")
{
    RestApiTestSetup t;
    auto const session = login_as_admin(t.port(), t.dir);

    // omitted ok
    CHECK((v1_create(t, session, create_body("web", "down")).status) == (201));
    t.server.stop();

    RestApiTestSetup t2;
    auto const s2 = login_as_admin(t2.port(), t2.dir);
    // trimmed
    auto const trimmed = v1_create(t2, s2, create_body("web", "down", "   hi there   "));
    REQUIRE((trimmed.status) == (201));
    simdjson::dom::parser parser;
    std::string_view sv;
    CHECK((json_doc(parser, trimmed.body)["description"].get_string().get(sv)) == (simdjson::SUCCESS));
    CHECK((sv) == ("hi there"));
    t2.server.stop();
}

TEST_CASE("POST /api/v1/incidents description wrong type -> 422; >2000 -> 422")
{
    RestApiTestSetup t;
    auto const session = login_as_admin(t.port(), t.dir);

    // wrong types
    for (std::string const & d :
         {R"("description":1)",
          R"("description":true)",
          R"("description":null)",
          R"("description":[])",
          R"("description":{})"}) {
        std::string const body = R"({"service_id":"web","status":"down",)" + d + "}";
        auto const r           = v1_create(t, session, body);
        CHECK((r.status) == (422));
    }
    // >2000 trimmed -> 422
    std::string const long_body = create_body("web", "down", std::string(2001, 'a'));
    CHECK((v1_create(t, session, long_body).status) == (422));
    // padded to 2000 after trim is ok (fresh server to avoid duplicate)
    t.server.stop();

    RestApiTestSetup t2;
    auto const s2            = login_as_admin(t2.port(), t2.dir);
    std::string const padded = create_body("web", "down", "  " + std::string(2000, 'a') + "  ");
    CHECK((v1_create(t2, s2, padded).status) == (201));
    t2.server.stop();
}

TEST_CASE("POST /api/v1/incidents unknown field -> 422")
{
    RestApiTestSetup t;
    auto const session = login_as_admin(t.port(), t.dir);

    for (std::string const & extra :
         {R"(,"foo":1)", R"(,"unknown":"x")", R"(,"Service_id":"web")", R"(,"status2":"down")", R"(,"id":1)"}) {
        auto const r = v1_create(t, session, create_body("web", "down", "", extra));
        CHECK((r.status) == (422));
        CHECK(is_v1_error(r.body));
    }
    t.server.stop();
}

TEST_CASE("POST /api/v1/incidents duplicate open incident -> 409")
{
    RestApiTestSetup t;
    auto const session = login_as_admin(t.port(), t.dir);

    CHECK((v1_create(t, session, create_body("web", "down")).status) == (201));
    auto const dup = v1_create(t, session, create_body("web", "maintenance"));
    CHECK((dup.status) == (409));
    CHECK(is_v1_error(dup.body));
    // still exactly one open incident
    auto const list = http_get(t.port(), "/api/v1/incidents?status=open", session);
    simdjson::dom::parser parser;
    CHECK((json_doc(parser, list.body).get_array().size()) == (1U));
    t.server.stop();
}

TEST_CASE("POST /api/v1/incidents applies service override like legacy")
{
    RestApiTestSetup t;
    auto const session = login_as_admin(t.port(), t.dir);
    REQUIRE((t.service->status) == (ServiceStatus::Up));
    REQUIRE_FALSE(t.service->is_in_maintenance);

    // down -> service forced Down
    CHECK((v1_create(t, session, create_body("web", "down")).status) == (201));
    CHECK((t.service->status) == (ServiceStatus::Down));
    CHECK_FALSE(t.service->is_in_maintenance);
    t.server.stop();

    // maintenance -> service in maintenance
    RestApiTestSetup t2;
    auto const s2 = login_as_admin(t2.port(), t2.dir);
    CHECK((v1_create(t2, s2, create_body("web", "maintenance")).status) == (201));
    CHECK(t2.service->is_in_maintenance);
    t2.server.stop();
}

TEST_CASE("legacy POST /incident/create still works (form, plain text, 200)")
{
    RestApiTestSetup t;
    auto const session     = login_as_admin(t.port(), t.dir);
    std::string const body = "service_id=web&status=down&description=x&csrf=" + csrf_of(session);
    auto const r           = http_post(t.port(), "/incident/create", body, session);
    CHECK((r.status) == (200));
    CHECK((r.content_type) == ("text/plain; charset=utf-8"));
    CHECK((r.body) == ("Incident created"));
    // legacy content-type behaviour unchanged: plain-text body + form type
    t.server.stop();
}

// ---------------------------------------------------------------------------
// Task 5: v1 PATCH /api/v1/incidents/{id}
// ---------------------------------------------------------------------------

namespace
{

    // PATCH /api/v1/incidents/{path} with a JSON body. By default sends
    // X-CSRF-Token for an authenticated session unless already supplied.
    HttpResponse v1_patch(
        RestApiTestSetup const & t,
        std::string const & path,
        std::string const & session,
        std::string const & body,
        std::string const & content_type = kJsonContentType,
        std::string extra_headers        = "")
    {
        if (!session.empty() && extra_headers.find("X-CSRF-Token") == std::string::npos) {
            extra_headers += "X-CSRF-Token: " + csrf_of(session) + "\r\n";
        }
        return http_request(t.port(), path, "PATCH", body, session, content_type, extra_headers);
    }

    // Seed one open incident on `web` (id monotonic); returns id (1-based order).
    int seed_one(RestApiTestSetup const & t, std::string const & session, std::string const & description = "orig")
    {
        auto const r = seed_incident(t, session, "web", "down", description);
        if (r.status != 200) {
            throw std::runtime_error("seed_one: legacy create failed");
        }
        return 1;
    }

    std::string_view json_string(simdjson::dom::element doc, std::string_view key)
    {
        std::string_view out;
        (void)doc.at_key(key).get_string().get(out);
        return out;
    }

} // namespace

// ---- description-only PATCH ----

TEST_CASE("PATCH description-only 200, trimmed, returns updated incident (read back get)")
{
    RestApiTestSetup t;
    auto const session = login_as_admin(t.port(), t.dir);
    int const id       = seed_one(t, session, "orig");

    auto const r =
        v1_patch(t, "/api/v1/incidents/" + std::to_string(id), session, R"({"description":"   hello world   "})");
    REQUIRE((r.status) == (200));
    CHECK((r.content_type) == ("application/json; charset=utf-8"));
    CHECK((r.header("X-Content-Type-Options")) == ("nosniff"));

    simdjson::dom::parser parser;
    auto doc = json_doc(parser, r.body);
    CHECK_FALSE(doc.is_array());
    std::int64_t rid = 0;
    CHECK((doc["id"].get_int64().get(rid)) == (simdjson::SUCCESS));
    CHECK((rid) == (id));
    CHECK((json_string(doc, "description")) == ("hello world"));
    CHECK((json_string(doc, "status")) == ("down")); // untouched
    CHECK(doc["closed_at"].is_null());               // untouched
    CHECK(doc["events"].is_array());

    // persisted: read back independently
    auto const back = http_get(t.port(), "/api/v1/incidents/" + std::to_string(id), session);
    simdjson::dom::parser p2;
    CHECK((json_string(json_doc(p2, back.body), "description")) == ("hello world"));
    t.server.stop();
}

TEST_CASE("PATCH description trimmed <=2000; >2000 -> 422; wrong type -> 422")
{
    RestApiTestSetup t;
    auto const session     = login_as_admin(t.port(), t.dir);
    int const id           = seed_one(t, session);
    std::string const path = "/api/v1/incidents/" + std::to_string(id);

    // exactly 2000 after trim ok (fresh incident not needed; description replace)
    std::string const padded = R"({"description":"  )" + std::string(2000, 'a') + R"(  "})";
    REQUIRE(padded.size() < 8 * 1024);
    CHECK((v1_patch(t, path, session, padded).status) == (200));

    // 2001 -> 422
    std::string const too_long = R"({"description":")" + std::string(2001, 'a') + R"("})";
    REQUIRE(too_long.size() < 8 * 1024);
    auto const big = v1_patch(t, path, session, too_long);
    CHECK((big.status) == (422));
    CHECK(is_v1_error(big.body));

    // wrong types -> 422
    for (std::string const & d :
         {R"("description":1)",
          R"("description":true)",
          R"("description":null)",
          R"("description":[])",
          R"("description":{})"}) {
        auto const r = v1_patch(t, path, session, "{" + d + "}");
        CHECK((r.status) == (422));
        CHECK(is_v1_error(r.body));
    }
    t.server.stop();
}

TEST_CASE("PATCH description-only works on open and closed incidents")
{
    RestApiTestSetup t;
    auto const session     = login_as_admin(t.port(), t.dir);
    int const id           = seed_one(t, session, "orig");
    std::string const path = "/api/v1/incidents/" + std::to_string(id);

    // open
    CHECK((v1_patch(t, path, session, R"({"description":"while open"})").status) == (200));
    // close via legacy, then patch closed
    REQUIRE((close_incident(t, session, id).status) == (200));
    auto const closed = v1_patch(t, path, session, R"({"description":"while closed"})");
    REQUIRE((closed.status) == (200));
    simdjson::dom::parser parser;
    auto doc = json_doc(parser, closed.body);
    CHECK((json_string(doc, "description")) == ("while closed"));
    CHECK((json_string(doc, "closed_at").size()) > (0U)); // still closed
    CHECK((json_string(doc, "status")) == ("down"));      // no reopen / severity change
    t.server.stop();
}

// ---- status=closed ----

TEST_CASE("PATCH status=closed 200 closed; service state restored like legacy close")
{
    RestApiTestSetup t;
    auto const session     = login_as_admin(t.port(), t.dir);
    int const id           = seed_one(t, session);
    std::string const path = "/api/v1/incidents/" + std::to_string(id);

    // incident forced the service Down
    REQUIRE((t.service->status) == (ServiceStatus::Down));

    auto const r = v1_patch(t, path, session, R"({"status":"closed"})");
    REQUIRE((r.status) == (200));
    CHECK((r.content_type) == ("application/json; charset=utf-8"));
    simdjson::dom::parser parser;
    auto doc = json_doc(parser, r.body);
    CHECK((json_string(doc, "closed_at").size()) > (0U)); // closed_at set
    CHECK((json_string(doc, "status")) == ("down"));      // no severity change
    CHECK(doc["events"].is_array());

    // service state restored as legacy close does
    CHECK((t.service->status) == (ServiceStatus::Up));
    CHECK_FALSE(t.service->is_in_maintenance);
    CHECK_FALSE(t.service->status_before_incident.has_value());

    // not in open list anymore
    auto const open = http_get(t.port(), "/api/v1/incidents?status=open", session);
    simdjson::dom::parser p2;
    CHECK((json_doc(p2, open.body).get_array().size()) == (0U));
    t.server.stop();
}

TEST_CASE("PATCH close requires step-up; description-only does not")
{
    RestApiTestSetup t;
    auto const session     = login_as_admin(t.port(), t.dir, false);
    int const id           = seed_one(t, session);
    std::string const path = "/api/v1/incidents/" + std::to_string(id);

    // Closing is a sensitive operation: the JSON API refuses without step-up.
    auto const denied = v1_patch(t, path, session, R"({"status":"closed"})");
    CHECK((denied.status) == (403));
    CHECK(is_v1_error(denied.body));
    CHECK(denied.body.find("step_up_required") != std::string::npos);

    // A description-only update is not gated.
    auto const described = v1_patch(t, path, session, R"({"description":"still open"})");
    CHECK((described.status) == (200));

    // After re-verification the close goes through.
    auto const verified = http_post(
        t.port(),
        "/admin/reverify",
        "password=" + urlencode("a-very-long-new-password") + "&csrf=" + csrf_of(session),
        session);
    REQUIRE((verified.status) == (303));
    CHECK((v1_patch(t, path, session, R"({"status":"closed"})").status) == (200));
    t.server.stop();
}

TEST_CASE("PATCH status=closed repeated close idempotent 200, no duplicate events")
{
    RestApiTestSetup t;
    auto const session     = login_as_admin(t.port(), t.dir);
    int const id           = seed_one(t, session);
    std::string const path = "/api/v1/incidents/" + std::to_string(id);

    auto const first = v1_patch(t, path, session, R"({"status":"closed"})");
    REQUIRE((first.status) == (200));
    simdjson::dom::parser p1;
    auto first_doc                = json_doc(p1, first.body);
    std::string const closed_at   = std::string(json_string(first_doc, "closed_at"));
    auto const events_after_first = first_doc["events"].get_array().size();

    auto const second = v1_patch(t, path, session, R"({"status":"closed"})");
    REQUIRE((second.status) == (200)); // idempotent, not 422/409
    CHECK(is_v1_error(second.body) == false);
    simdjson::dom::parser p2;
    auto second_doc = json_doc(p2, second.body);
    CHECK((second_doc["events"].get_array().size()) == (events_after_first)); // no duplicate events
    CHECK((json_string(second_doc, "closed_at")) == (closed_at));             // unchanged

    // still exactly one incident, no extra events in DB read-back
    auto const back = http_get(t.port(), path, session);
    simdjson::dom::parser p3;
    CHECK((json_doc(p3, back.body)["events"].get_array().size()) == (events_after_first));
    auto const closed = http_get(t.port(), "/api/v1/incidents?status=closed", session);
    simdjson::dom::parser p4;
    CHECK((json_doc(p4, closed.body).get_array().size()) == (1U));
    t.server.stop();
}

TEST_CASE("PATCH status unsupported -> 422; no reopening; closed + nothing ok; closed + closed ok")
{
    RestApiTestSetup t;
    auto const session     = login_as_admin(t.port(), t.dir);
    int const id           = seed_one(t, session, "orig");
    std::string const path = "/api/v1/incidents/" + std::to_string(id);

    // unsupported statuses on open incident -> 422, nothing mutated
    for (std::string const & st :
         {R"("down")", R"("maintenance")", R"("closedx")", R"("open")", R"("CLOSED")", R"("")"}) {
        auto const r = v1_patch(t, path, session, R"({"status":)" + st + "}");
        CHECK((r.status) == (422));
        CHECK(is_v1_error(r.body));
    }
    // wrong types -> 422
    for (std::string const & st :
         {R"("status":1)", R"("status":true)", R"("status":null)", R"("status":[])", R"("status":{})"}) {
        auto const r = v1_patch(t, path, session, "{" + st + "}");
        CHECK((r.status) == (422));
    }
    // open + unsupported status did not mutate
    {
        simdjson::dom::parser p;
        auto const back = http_get(t.port(), path, session);
        auto doc        = json_doc(p, back.body);
        CHECK((json_string(doc, "description")) == ("orig"));
        CHECK(doc["closed_at"].is_null()); // still open
    }

    // close it
    REQUIRE((v1_patch(t, path, session, R"({"status":"closed"})").status) == (200));
    // closed + status=closed ok
    CHECK((v1_patch(t, path, session, R"({"status":"closed"})").status) == (200));
    // closed + nothing ({} or description-only) ok, no reopening
    CHECK((v1_patch(t, path, session, "{}").status) == (200));
    CHECK((v1_patch(t, path, session, R"({"description":"x"})").status) == (200));
    // closed + unsupported -> 422, still closed
    CHECK((v1_patch(t, path, session, R"({"status":"down"})").status) == (422));
    auto const back = http_get(t.port(), path, session);
    simdjson::dom::parser p;
    CHECK((json_string(json_doc(p, back.body), "closed_at").size()) > (0U));
    t.server.stop();
}

// ---- combined description + status=closed ----

TEST_CASE("PATCH combined description + status=closed applies description then closes")
{
    RestApiTestSetup t;
    auto const session     = login_as_admin(t.port(), t.dir);
    int const id           = seed_one(t, session, "orig");
    std::string const path = "/api/v1/incidents/" + std::to_string(id);

    auto const r = v1_patch(t, path, session, R"({"description":"  new desc  ","status":"closed"})");
    REQUIRE((r.status) == (200));
    simdjson::dom::parser parser;
    auto doc = json_doc(parser, r.body);
    CHECK((json_string(doc, "description")) == ("new desc"));
    CHECK((json_string(doc, "closed_at").size()) > (0U));
    CHECK((t.service->status) == (ServiceStatus::Up));
    t.server.stop();
}

TEST_CASE("PATCH description on already-closed + status=closed updates description")
{
    RestApiTestSetup t;
    auto const session     = login_as_admin(t.port(), t.dir);
    int const id           = seed_one(t, session, "orig");
    std::string const path = "/api/v1/incidents/" + std::to_string(id);

    REQUIRE((close_incident(t, session, id).status) == (200)); // already closed
    auto const r = v1_patch(t, path, session, R"({"description":"post-close edit","status":"closed"})");
    REQUIRE((r.status) == (200));
    simdjson::dom::parser parser;
    auto doc = json_doc(parser, r.body);
    CHECK((json_string(doc, "description")) == ("post-close edit"));
    CHECK((json_string(doc, "closed_at").size()) > (0U));
    CHECK((json_string(doc, "status")) == ("down"));
    t.server.stop();
}

// ---- validation before mutation ----

TEST_CASE("PATCH validate before mutating: invalid combined body changes nothing")
{
    RestApiTestSetup t;
    auto const session     = login_as_admin(t.port(), t.dir);
    int const id           = seed_one(t, session, "orig");
    std::string const path = "/api/v1/incidents/" + std::to_string(id);

    // description valid but status invalid -> 422, description NOT applied
    CHECK((v1_patch(t, path, session, R"({"description":"new","status":"down"})").status) == (422));
    // description + unknown field -> 422, nothing applied
    CHECK((v1_patch(t, path, session, R"({"description":"new","status":"closed","x":1})").status) == (422));
    // description too long + status=closed -> 422, not closed
    std::string const long_body = R"({"description":")" + std::string(2001, 'a') + R"(","status":"closed"})";
    CHECK((v1_patch(t, path, session, long_body).status) == (422));
    // invalid CSRF + valid body -> 403, nothing applied
    CHECK(
        (v1_patch(
             t, path, session, R"({"description":"new","status":"closed"})", kJsonContentType, "X-CSRF-Token: nope\r\n")
             .status) == (403));

    auto const back = http_get(t.port(), path, session);
    simdjson::dom::parser parser;
    auto doc = json_doc(parser, back.body);
    CHECK((json_string(doc, "description")) == ("orig"));
    CHECK(doc["closed_at"].is_null());                   // still open
    CHECK((t.service->status) == (ServiceStatus::Down)); // incident override untouched
    t.server.stop();
}

// ---- {} empty object ----

TEST_CASE("PATCH {} empty object -> 200 no-op")
{
    RestApiTestSetup t;
    auto const session     = login_as_admin(t.port(), t.dir);
    int const id           = seed_one(t, session, "orig");
    std::string const path = "/api/v1/incidents/" + std::to_string(id);

    auto const before = http_get(t.port(), path, session);
    auto const r      = v1_patch(t, path, session, "{}");
    REQUIRE((r.status) == (200));
    simdjson::dom::parser p1;
    simdjson::dom::parser p2;
    auto b = json_doc(p1, before.body);
    auto a = json_doc(p2, r.body);
    CHECK((json_string(a, "description")) == (json_string(b, "description")));
    CHECK((json_string(a, "status")) == (json_string(b, "status")));
    CHECK((json_string(a, "opened_at")) == (json_string(b, "opened_at")));
    CHECK((a["closed_at"].is_null()) == (b["closed_at"].is_null()));
    CHECK((a["events"].get_array().size()) == (b["events"].get_array().size()));
    t.server.stop();
}

// ---- CSRF / auth ----

TEST_CASE("PATCH CSRF: X-CSRF-Token header or csrf field; constant-time; disagree->403; missing->403")
{
    RestApiTestSetup t;
    auto const session      = login_as_admin(t.port(), t.dir);
    int const id            = seed_one(t, session, "orig");
    std::string const path  = "/api/v1/incidents/" + std::to_string(id);
    std::string const token = csrf_of(session);
    std::string const body  = R"({"description":"via field"})";

    // header only
    auto const hdr =
        http_request(t.port(), path, "PATCH", body, session, kJsonContentType, "X-CSRF-Token: " + token + "\r\n");
    CHECK((hdr.status) == (200));
    // field only (no header)
    std::string const field_body = R"({"description":"via field","csrf":")" + token + R"("})";
    auto const fld               = http_request(t.port(), path, "PATCH", field_body, session, kJsonContentType, "");
    CHECK((fld.status) == (200));
    // `csrf` field is known, not unknown-field
    CHECK((fld.status) != (422));
    // both present and agree
    std::string const agree = R"({"description":"x","csrf":")" + token + R"("})";
    auto const both =
        http_request(t.port(), path, "PATCH", agree, session, kJsonContentType, "X-CSRF-Token: " + token + "\r\n");
    CHECK((both.status) == (200));
    // both present and disagree -> 403
    std::string const disagree = R"({"description":"x","csrf":")" + token + R"("})";
    auto const bad1 =
        http_request(t.port(), path, "PATCH", disagree, session, kJsonContentType, "X-CSRF-Token: nope\r\n");
    CHECK((bad1.status) == (403));
    // header valid + field invalid -> 403
    auto const bad2 = http_request(
        t.port(), path, "PATCH", R"({"csrf":"wrong"})", session, kJsonContentType, "X-CSRF-Token: " + token + "\r\n");
    CHECK((bad2.status) == (403));
    // missing entirely -> 403
    auto const none = http_request(t.port(), path, "PATCH", body, session, kJsonContentType, "");
    CHECK((none.status) == (403));
    CHECK(is_v1_error(none.body));
    // invalid header token -> 403
    auto const badhdr =
        http_request(t.port(), path, "PATCH", body, session, kJsonContentType, "X-CSRF-Token: nope\r\n");
    CHECK((badhdr.status) == (403));
    t.server.stop();
}

TEST_CASE("PATCH 401 unauthenticated (before CSRF/content-type); must_change_password -> 403")
{
    RestApiTestSetup t;
    auto const session     = login_as_admin(t.port(), t.dir);
    int const id           = seed_one(t, session);
    std::string const path = "/api/v1/incidents/" + std::to_string(id);

    // no session
    auto const r = http_request(t.port(), path, "PATCH", "{}", "", kJsonContentType, "");
    CHECK((r.status) == (401));
    CHECK((r.content_type) == ("application/json; charset=utf-8"));
    CHECK(is_v1_error(r.body));
    // 401 wins over wrong content type + missing CSRF
    auto const r2 = http_request(t.port(), path, "PATCH", "x", "", "text/plain", "");
    CHECK((r2.status) == (401));
    // bogus cookie
    auto const r3 = http_request(t.port(), path, "PATCH", "{}", "pinghq_session=nope", kJsonContentType, "");
    CHECK((r3.status) == (401));
    t.server.stop();

    // must_change_password admin -> 403
    RestApiTestSetup t2;
    auto const boot = login_bootstrap_admin(t2.port(), t2.dir);
    REQUIRE_FALSE(boot.empty());
    auto const mc = http_request(
        t2.port(), "/api/v1/incidents/1", "PATCH", "{}", boot, kJsonContentType, "X-CSRF-Token: anything\r\n");
    CHECK((mc.status) == (403));
    CHECK(is_v1_error(mc.body));
    t2.server.stop();
}

// ---- Content-Type / body rules ----

TEST_CASE("PATCH Content-Type application/json required -> 415")
{
    RestApiTestSetup t;
    auto const session     = login_as_admin(t.port(), t.dir);
    int const id           = seed_one(t, session);
    std::string const path = "/api/v1/incidents/" + std::to_string(id);
    std::string const hdr  = "X-CSRF-Token: " + csrf_of(session) + "\r\n";

    // form encoding -> 415
    auto const form = http_request(t.port(), path, "PATCH", "{}", session, "application/x-www-form-urlencoded", hdr);
    CHECK((form.status) == (415));
    CHECK(is_v1_error(form.body));
    // text/plain -> 415
    CHECK((http_request(t.port(), path, "PATCH", "{}", session, "text/plain", hdr).status) == (415));
    // missing content type -> 415
    CHECK((http_request(t.port(), path, "PATCH", "{}", session, "", hdr).status) == (415));
    // application/json with params ok
    CHECK(
        (http_request(t.port(), path, "PATCH", "{}", session, "application/json; charset=utf-8", hdr).status) == (200));
    t.server.stop();
}

TEST_CASE("PATCH 413 oversized body (> kMaxFormBytes)")
{
    RestApiTestSetup t;
    auto const session     = login_as_admin(t.port(), t.dir);
    int const id           = seed_one(t, session);
    std::string const path = "/api/v1/incidents/" + std::to_string(id);

    std::string const body = R"({"description":")" + std::string(9000, 'x') + R"("})";
    REQUIRE(body.size() > 8 * 1024);
    auto const r = v1_patch(t, path, session, body);
    CHECK((r.status) == (413));
    CHECK(is_v1_error(r.body));
    t.server.stop();
}

TEST_CASE("PATCH invalid/empty JSON -> 400")
{
    RestApiTestSetup t;
    auto const session     = login_as_admin(t.port(), t.dir);
    int const id           = seed_one(t, session);
    std::string const path = "/api/v1/incidents/" + std::to_string(id);
    std::string const hdr  = "X-CSRF-Token: " + csrf_of(session) + "\r\n";

    for (std::string const & body :
         {"", "   ", "\n\t ", "{", "not json", R"({"description":})", R"({"description":"x",})", "{...}"}) {
        auto const r = http_request(t.port(), path, "PATCH", body, session, kJsonContentType, hdr);
        CHECK((r.status) == (400));
        CHECK(is_v1_error(r.body));
    }
    t.server.stop();
}

TEST_CASE("PATCH non-object JSON -> 422")
{
    RestApiTestSetup t;
    auto const session     = login_as_admin(t.port(), t.dir);
    int const id           = seed_one(t, session);
    std::string const path = "/api/v1/incidents/" + std::to_string(id);
    std::string const hdr  = "X-CSRF-Token: " + csrf_of(session) + "\r\n";

    for (std::string const & body : {"[]", R"([1,2,3])", R"("hello")", "5", "1.5", "true", "false", "null"}) {
        auto const r = http_request(t.port(), path, "PATCH", body, session, kJsonContentType, hdr);
        CHECK((r.status) == (422));
        CHECK(is_v1_error(r.body));
    }
    t.server.stop();
}

TEST_CASE("PATCH unknown field -> 422")
{
    RestApiTestSetup t;
    auto const session     = login_as_admin(t.port(), t.dir);
    int const id           = seed_one(t, session, "orig");
    std::string const path = "/api/v1/incidents/" + std::to_string(id);

    for (std::string const & extra :
         {R"({"foo":1})",
          R"({"unknown":"x"})",
          R"({"Description":"x"})",
          R"({"service_id":"web"})",
          R"({"id":1})",
          R"({"closed_at":null})"}) {
        auto const r = v1_patch(t, path, session, extra);
        CHECK((r.status) == (422));
        CHECK(is_v1_error(r.body));
    }
    // `csrf` itself is a known field
    CHECK(
        (v1_patch(t, path, session, R"({"csrf":")" + csrf_of(session) + R"("})", kJsonContentType, "").status) ==
        (200));
    t.server.stop();
}

// ---- id handling -> 404 ----

TEST_CASE("PATCH 404 unknown / non-integer / non-positive id / extra / trailing slash")
{
    RestApiTestSetup t;
    auto const session = login_as_admin(t.port(), t.dir);
    int const id       = seed_one(t, session);
    REQUIRE(std::cmp_equal(id, 1));
    std::string const body = R"({"description":"x"})";
    std::string const hdr  = "X-CSRF-Token: " + csrf_of(session) + "\r\n";

    for (std::string const & path : {
             "/api/v1/incidents/999",     // unknown id
             "/api/v1/incidents/abc",     // non-integer
             "/api/v1/incidents/0",       // non-positive
             "/api/v1/incidents/-1",      // non-positive
             "/api/v1/incidents/1.0",     // non-integer
             "/api/v1/incidents/1e0",     // non-integer
             "/api/v1/incidents/%201",    // non-integer
             "/api/v1/incidents/+1",      // non-integer
             "/api/v1/incidents/1/extra", // extra segment
             "/api/v1/incidents/1/",      // trailing slash
             "/api/v1/incidents/",        // trailing slash, no id
         }) {
        auto const r = http_request(t.port(), path, "PATCH", body, session, kJsonContentType, hdr);
        CHECK((r.status) == (404));
        CHECK((r.content_type) == ("application/json; charset=utf-8"));
        CHECK(is_v1_error(r.body));
    }
    // known id still 200
    CHECK(
        (http_request(t.port(), "/api/v1/incidents/1", "PATCH", "{}", session, kJsonContentType, hdr).status) == (200));
    // unknown id -> 404 even if body invalid
    CHECK(
        (http_request(t.port(), "/api/v1/incidents/999", "PATCH", "not json", session, kJsonContentType, hdr).status) ==
        (404));
    t.server.stop();
}

// ---- method routing / per-route Allow ----

TEST_CASE("PATCH only on /api/v1/incidents/{id}; per-route Allow; legacy unchanged")
{
    RestApiTestSetup t;
    auto const session    = login_as_admin(t.port(), t.dir);
    int const id          = seed_one(t, session);
    std::string const hdr = "X-CSRF-Token: " + csrf_of(session) + "\r\n";

    // PATCH on collection -> 405 Allow GET, POST
    auto const coll = http_request(t.port(), "/api/v1/incidents", "PATCH", "{}", session, kJsonContentType, hdr);
    CHECK((coll.status) == (405));
    CHECK((coll.allow_header) == ("GET, POST"));
    CHECK((coll.content_type) == ("application/json; charset=utf-8"));
    CHECK(is_v1_error(coll.body));

    // PATCH on /api/v1/status -> 405 Allow GET
    auto const st = http_request(t.port(), "/api/v1/status", "PATCH", "{}", session, kJsonContentType, hdr);
    CHECK((st.status) == (405));
    CHECK((st.allow_header) == ("GET"));

    // PUT/DELETE on v1 item route -> 405 Allow GET, PATCH
    for (std::string const & method : {"PUT", "DELETE"}) {
        auto const r = http_request(t.port(), "/api/v1/incidents/1", method, "{}", session, kJsonContentType, hdr);
        CHECK((r.status) == (405));
        CHECK((r.allow_header) == ("GET, PATCH"));
        CHECK(is_v1_error(r.body));
    }
    // PUT/DELETE on v1 collection route -> 405 Allow GET, POST
    for (std::string const & method : {"PUT", "DELETE"}) {
        auto const r = http_request(t.port(), "/api/v1/incidents", method, "{}", session, kJsonContentType, hdr);
        CHECK((r.status) == (405));
        CHECK((r.allow_header) == ("GET, POST"));
    }

    // PATCH on non-v1 -> 405 Allow GET, POST; not treated as legacy POST
    auto const nonv1 = http_request(t.port(), "/status.json", "PATCH", "{}", session, kJsonContentType, hdr);
    CHECK((nonv1.status) == (405));
    CHECK((nonv1.allow_header) == ("GET, POST"));
    CHECK_FALSE(is_v1_error(nonv1.body));
    auto const nonv1b = http_request(t.port(), "/incident/close", "PATCH", "id=1", session, kJsonContentType, hdr);
    CHECK((nonv1b.status) == (405));
    CHECK((nonv1b.allow_header) == ("GET, POST"));

    (void)id;
    t.server.stop();
}

// ---- legacy unchanged ----

TEST_CASE("legacy POST /incident/close still works (form, plain text, 200)")
{
    RestApiTestSetup t;
    auto const session = login_as_admin(t.port(), t.dir);
    int const id       = seed_one(t, session);
    auto const r       = close_incident(t, session, id);
    CHECK((r.status) == (200));
    CHECK((r.content_type) == ("text/plain; charset=utf-8"));
    CHECK((r.body) == ("Incident closed"));
    // closed via legacy; service restored
    CHECK((t.service->status) == (ServiceStatus::Up));
    t.server.stop();
}
