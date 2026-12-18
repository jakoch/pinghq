// Copyright 2026 Jens A. Koch.
// SPDX-License-Identifier: MIT
// This file is part of jakoch/pinghq.

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include <mongoose.h>

#include "core/config/Config.h"
#include "core/storage/Storage.h"
#include "core/web/SseConnectionRegistry.h"
#include "core/web/WebServer.h"
#include "http_client.h"
#include "test_util.h"

namespace
{

    // Minimal mock connection for testing registration logic only
    // Uses a unique pointer value as connection identifier
    struct MockConnection
    {
            // Use a counter to generate unique "pointer" values
            static inline uintptr_t counter = 0;
            uintptr_t id                    = ++counter;
            std::string ip;
    };

    MockConnection* make_mock_connection(std::string_view ip)
    {
        auto* mc = new MockConnection();
        mc->ip   = std::string(ip);
        return mc;
    }

    void free_mock_connection(MockConnection* c)
    {
        delete c;
    }

    // Cast to mg_connection* for API compatibility
    // We use the MockConnection's address as a unique identifier
    inline struct mg_connection* to_mg_connection(MockConnection* c)
    {
        return reinterpret_cast<struct mg_connection*>(c);
    }

} // namespace

TEST_CASE("SseConnectionRegistry::register_connection enforces per-IP limit")
{
    SseConnectionRegistry registry;
    std::string ip = "192.168.1.1";
    std::vector<MockConnection*> conns;

    // Register 100 connections from same IP
    for (int i = 0; i < 100; ++i) {
        MockConnection* c = make_mock_connection(ip);
        CHECK(registry.register_connection(to_mg_connection(c), ip) == true);
        conns.push_back(c);
    }
    // 101st should fail
    MockConnection* c = make_mock_connection(ip);
    CHECK(registry.register_connection(to_mg_connection(c), ip) == false);
    free_mock_connection(c);

    // Cleanup
    for (auto* conn : conns) {
        free_mock_connection(conn);
    }
}

TEST_CASE("SseConnectionRegistry::register_connection enforces global limit")
{
    SseConnectionRegistry registry;
    std::vector<MockConnection*> conns;

    for (int i = 0; i < 500; ++i) {
        std::string ip    = "10.0.0." + std::to_string(i);
        MockConnection* c = make_mock_connection(ip);
        CHECK(registry.register_connection(to_mg_connection(c), ip) == true);
        conns.push_back(c);
    }
    MockConnection* c = make_mock_connection("10.0.0.500");
    CHECK(registry.register_connection(to_mg_connection(c), "10.0.0.500") == false);
    free_mock_connection(c);

    // Cleanup
    for (auto* conn : conns) {
        free_mock_connection(conn);
    }
}

TEST_CASE("SseConnectionRegistry::unregister_connection decrements count")
{
    SseConnectionRegistry registry;
    MockConnection* c = make_mock_connection("192.168.1.1");
    registry.register_connection(to_mg_connection(c), "192.168.1.1");
    CHECK((registry.connection_count()) == (1));
    registry.unregister_connection(to_mg_connection(c));
    CHECK((registry.connection_count()) == (0));

    free_mock_connection(c);
}

TEST_CASE("SseConnectionRegistry::connection_count returns correct count")
{
    SseConnectionRegistry registry;
    CHECK((registry.connection_count()) == (0));

    MockConnection* c1 = make_mock_connection("192.168.1.1");
    registry.register_connection(to_mg_connection(c1), "192.168.1.1");
    CHECK((registry.connection_count()) == (1));

    MockConnection* c2 = make_mock_connection("192.168.1.2");
    registry.register_connection(to_mg_connection(c2), "192.168.1.2");
    CHECK((registry.connection_count()) == (2));

    registry.unregister_connection(to_mg_connection(c1));
    CHECK((registry.connection_count()) == (1));

    registry.unregister_connection(to_mg_connection(c2));
    CHECK((registry.connection_count()) == (0));

    free_mock_connection(c1);
    free_mock_connection(c2);
}

TEST_CASE("SseConnectionRegistry::register_connection rejects duplicate connection pointer")
{
    SseConnectionRegistry registry;
    MockConnection* c = make_mock_connection("192.168.1.1");
    CHECK(registry.register_connection(to_mg_connection(c), "192.168.1.1") == true);
    // Registering the same connection pointer again should fail
    CHECK_FALSE(registry.register_connection(to_mg_connection(c), "192.168.1.1"));
    CHECK((registry.connection_count()) == (1));

    free_mock_connection(c);
}

TEST_CASE("SseConnectionRegistry::unregister_connection handles unknown connection gracefully")
{
    SseConnectionRegistry registry;
    MockConnection* c = make_mock_connection("192.168.1.1");
    // Unregistering a connection that was never registered should not crash
    registry.unregister_connection(to_mg_connection(c));
    CHECK((registry.connection_count()) == (0));

    free_mock_connection(c);
}

TEST_CASE("SseConnectionRegistry::broadcast handles empty registry")
{
    SseConnectionRegistry registry;
    // Should not crash when broadcasting to empty registry
    registry.broadcast("test", "{}");
    CHECK((registry.connection_count()) == (0));
}

TEST_CASE("SseConnectionRegistry::format_event uses the SSE wire format")
{
    CHECK(
        (SseConnectionRegistry::format_event("status.updated", R"({"up":1})")) ==
        ("event: status.updated\ndata: {\"up\":1}\n\n"));
}

TEST_CASE("SseConnectionRegistry::broadcast queues events for the poll thread")
{
    SseConnectionRegistry registry;
    registry.broadcast("incident.created", "{}");
    registry.broadcast("incident.closed", "{}");
    CHECK((registry.pending_event_count()) == (2));

    // With no live connections the flush still drains the queue.
    registry.flush_pending();
    CHECK((registry.pending_event_count()) == (0));
}

TEST_CASE("SseConnectionRegistry::pending queue is bounded")
{
    SseConnectionRegistry registry;
    for (int i = 0; i < 2000; ++i) {
        registry.broadcast("test", "{}");
    }
    CHECK((registry.pending_event_count()) == (1024));
}

TEST_CASE("SseConnectionRegistry::send_heartbeat handles empty registry")
{
    SseConnectionRegistry registry;
    // Should not crash when sending heartbeat to empty registry
    registry.send_heartbeat();
    CHECK((registry.connection_count()) == (0));
}

namespace
{

    // SSE responses never complete, so the probe stops at the header event and
    // grabs whatever body bytes arrived with the headers.
    struct SseProbe
    {
            std::string cookie;
            int status = 0;
            std::string content_type;
            std::string cache_control;
            std::string connection_header;
            std::string body;
            bool headers_done = false;
    };

    void sse_probe_event(struct mg_connection* c, int ev, void* ev_data)
    {
        auto* probe = static_cast<SseProbe*>(c->fn_data);
        if (ev == MG_EV_CONNECT) {
            std::string request = "GET /api/v1/events HTTP/1.1\r\nHost: 127.0.0.1\r\nConnection: close\r\n";
            if (!probe->cookie.empty()) {
                request += "Cookie: " + probe->cookie + "\r\n";
            }
            request += "\r\n";
            mg_send(c, request.data(), request.size());
        } else if (ev == MG_EV_HTTP_HDRS && !probe->headers_done) {
            auto* message          = static_cast<struct mg_http_message*>(ev_data);
            probe->status          = mg_http_status(message);
            auto const read_header = [message](char const * name) {
                struct mg_str* value = mg_http_get_header(message, name);
                return value == nullptr ? std::string() : std::string(value->buf, value->len);
            };
            probe->content_type      = read_header("Content-Type");
            probe->cache_control     = read_header("Cache-Control");
            probe->connection_header = read_header("Connection");
            if (message->head.len < c->recv.len) {
                auto const * body = reinterpret_cast<char const *>(c->recv.buf + message->head.len);
                probe->body.assign(body, c->recv.len - message->head.len);
            }
            probe->headers_done = true;
            c->is_closing       = 1;
        }
    }

    SseProbe sse_probe(std::uint16_t port, std::string const & cookie)
    {
        SseProbe probe;
        probe.cookie = cookie;
        struct mg_mgr mgr;
        mg_mgr_init(&mgr);
        std::string const url = "http://127.0.0.1:" + std::to_string(port);
        if (mg_http_connect(&mgr, url.c_str(), &sse_probe_event, &probe) != nullptr) {
            auto const deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
            while (!probe.headers_done && std::chrono::steady_clock::now() < deadline) {
                mg_mgr_poll(&mgr, 50);
            }
        }
        mg_mgr_free(&mgr);
        return probe;
    }

    struct SseTestServer
    {
            std::filesystem::path dir;
            Storage storage;
            Config cfg;
            WebServer server;

            SseTestServer() : dir(unique_temp_dir()), server(storage)
            {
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

            // Bootstrap session that has not gone through the forced password
            // change yet (must_change_password is still set).
            std::string bootstrap_session() const
            {
                auto const form         = http_get(port(), "/login");
                auto const nonce        = extract_hidden(form.body, "csrf");
                auto const nonce_cookie = form.header("Set-Cookie");
                auto const password     = read_text(dir / "initial_admin_password");
                auto const login        = http_post(
                    port(),
                    "/login",
                    "username=admin&password=" + urlencode(password) + "&csrf=" + nonce,
                    nonce_cookie);
                if (login.status != 303) {
                    throw std::runtime_error("bootstrap_session: login failed");
                }
                return cookie_from_set_cookie(login.header("Set-Cookie"));
            }
    };

} // namespace

TEST_CASE("GET /api/v1/events rejects unauthenticated")
{
    SseTestServer t;
    auto const probe = sse_probe(t.port(), "");
    CHECK((probe.status) == (303));
}

TEST_CASE("GET /api/v1/events rejects must_change_password session")
{
    SseTestServer t;
    auto const probe = sse_probe(t.port(), t.bootstrap_session());
    CHECK((probe.status) == (403));
}

TEST_CASE("GET /api/v1/events returns SSE headers for valid session")
{
    SseTestServer t;
    auto const session = login_as_admin(t.port(), t.dir);
    auto const probe   = sse_probe(t.port(), session);
    CHECK((probe.status) == (200));
    CHECK(probe.content_type.find("text/event-stream") != std::string::npos);
    CHECK(probe.cache_control.find("no-cache") != std::string::npos);
    CHECK(probe.connection_header.find("keep-alive") != std::string::npos);
    // Initial comment proves the stream is open and flushed immediately.
    CHECK(probe.body.find(": connected") != std::string::npos);
}
