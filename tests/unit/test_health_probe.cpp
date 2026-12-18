// Copyright 2026 Jens A. Koch.
// SPDX-License-Identifier: MIT
// This file is part of jakoch/pinghq.

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <string>

#include "core/web/HealthProbe.h"
#include "local_http_server.h"

namespace
{

    // "http://host:port/path" -> "host:port"
    std::string authority_of(std::string const & url)
    {
        auto const scheme_end = url.find("://");
        auto const host_begin = scheme_end + 3;
        auto const path_begin = url.find('/', host_begin);
        return url.substr(host_begin, path_begin - host_begin);
    }

} // namespace

TEST_CASE("health probe succeeds on 2xx")
{
    LocalHttpServer server;
    CHECK(probe_http_ok(server.url(), std::chrono::milliseconds(2000)));
}

TEST_CASE("health probe fails on non-2xx")
{
    LocalHttpServer server;
    server.respond(500);
    CHECK_FALSE(probe_http_ok(server.url(), std::chrono::milliseconds(2000)));
}

TEST_CASE("health probe treats 3xx as unhealthy")
{
    LocalHttpServer server;
    server.respond(302);
    CHECK_FALSE(probe_http_ok(server.url(), std::chrono::milliseconds(2000)));
}

TEST_CASE("health probe sends the Host header with the non-default port")
{
    LocalHttpServer server;
    CHECK(probe_http_ok(server.url(), std::chrono::milliseconds(2000)));
    auto const hosts = server.hosts();
    REQUIRE(hosts.size() == 1);
    CHECK(hosts.front() == authority_of(server.url()));
}

TEST_CASE("health probe gives up at the deadline when the peer never replies")
{
    LocalHttpServer server;
    server.hang();
    auto const timeout = std::chrono::milliseconds(300);
    auto const start   = std::chrono::steady_clock::now();
    CHECK_FALSE(probe_http_ok(server.url(), timeout));
    auto const elapsed = std::chrono::steady_clock::now() - start;
    CHECK(elapsed >= timeout);
    CHECK(elapsed < timeout + std::chrono::seconds(2));
}

TEST_CASE("health probe fails fast on a closed port")
{
    auto const timeout = std::chrono::milliseconds(500);
    auto const start   = std::chrono::steady_clock::now();
    CHECK_FALSE(probe_http_ok("http://127.0.0.1:1/", timeout));
    // A host that drops instead of refusing waits for the deadline, so only
    // require that the wait stays well below twice the timeout.
    CHECK(std::chrono::steady_clock::now() - start < timeout + std::chrono::milliseconds(500));
}
