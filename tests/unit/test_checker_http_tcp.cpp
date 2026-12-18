// Copyright 2026 Jens A. Koch.
// SPDX-License-Identifier: MIT
// This file is part of jakoch/pinghq.

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <string>
#include <thread>

#include <mongoose.h>

#include "core/check/Checker.h"
#include "core/config/Config.h"

namespace
{

    // In-process loopback listener. When `http` is true it answers requests with a
    // 200 response; otherwise it accepts connections but never sends any data.
    struct LoopbackServer
    {
            explicit LoopbackServer(bool http) : stop_(false)
            {
                mg_mgr_init(&mgr_);
                struct mg_connection* listener =
                    http ? mg_http_listen(&mgr_, "http://127.0.0.1:0", server_event, nullptr) :
                           mg_listen(&mgr_, "tcp://127.0.0.1:0", server_event, nullptr);
                REQUIRE(listener != nullptr);
                port_   = mg_ntohs(listener->loc.port);
                thread_ = std::thread([this] {
                    while (!stop_.load()) {
                        mg_mgr_poll(&mgr_, 10);
                    }
                });
            }

            ~LoopbackServer()
            {
                stop_.store(true);
                if (thread_.joinable()) {
                    thread_.join();
                }
                mg_mgr_free(&mgr_);
            }

            uint16_t port() const
            {
                return port_;
            }

        private:
            static void server_event(struct mg_connection* c, int ev, void* ev_data)
            {
                (void)ev_data;
                if (ev == MG_EV_HTTP_MSG) {
                    mg_http_reply(c, 200, "", "ok");
                }
            }

            mg_mgr mgr_{};
            std::atomic<bool> stop_;
            std::thread thread_;
            uint16_t port_ = 0;
    };

} // namespace

TEST_CASE("http check succeeds against loopback server")
{
    LoopbackServer server(true);
    Service svc;
    svc.type      = CheckType::Http;
    svc.target    = "http://127.0.0.1:" + std::to_string(server.port()) + "/";
    svc.method    = "GET";
    svc.timeout   = 2;
    CheckResult r = check_http(svc);
    CHECK(r.success);
    CHECK((r.status_code) == (200));
    CHECK(r.latency_ms >= 0.0);
    CHECK(r.error_message.empty());
}

TEST_CASE("http check honors an explicit port override")
{
    LoopbackServer server(true);
    Service svc;
    svc.type = CheckType::Http;
    // The URL points at a closed port; only `port` reaches the real server.
    svc.target    = "http://127.0.0.1:1/";
    svc.port      = server.port();
    svc.method    = "GET";
    svc.timeout   = 2;
    CheckResult r = check_http(svc);
    CHECK(r.success);
    CHECK((r.status_code) == (200));
    CHECK(r.error_message.empty());
}

TEST_CASE("http check respects timeout")
{
    LoopbackServer server(false); // accepts but never responds
    Service svc;
    svc.type      = CheckType::Http;
    svc.target    = "http://127.0.0.1:" + std::to_string(server.port()) + "/";
    svc.timeout   = 1;
    auto start    = std::chrono::steady_clock::now();
    CheckResult r = check_http(svc);
    auto elapsed  = std::chrono::steady_clock::now() - start;
    CHECK_FALSE(r.success);
    CHECK_FALSE(r.error_message.empty());
    CHECK(elapsed < std::chrono::seconds(3));
}

TEST_CASE("tcp check succeeds against loopback server")
{
    LoopbackServer server(false);
    Service svc;
    svc.type    = CheckType::Tcp;
    svc.target  = "127.0.0.1";
    svc.port    = server.port();
    svc.timeout = 2;
    CHECK(check_tcp(svc).success);
}

TEST_CASE("tcp check fails on a closed port")
{
    Service svc;
    svc.type      = CheckType::Tcp;
    svc.target    = "127.0.0.1";
    svc.port      = 1;
    svc.timeout   = 1;
    CheckResult r = check_tcp(svc);
    CHECK_FALSE(r.success);
    CHECK_FALSE(r.error_message.empty());
}

TEST_CASE("http check reports an unexpected status code")
{
    LoopbackServer server(true);
    Service svc;
    svc.type                  = CheckType::Http;
    svc.target                = "http://127.0.0.1:" + std::to_string(server.port()) + "/";
    svc.method                = "GET";
    svc.timeout               = 2;
    svc.expected_status_codes = {500};
    CheckResult const r       = check_http(svc);
    CHECK_FALSE(r.success);
    CHECK((r.status_code) == (200));
    CHECK(r.error_message.find("unexpected HTTP status code") != std::string::npos);
}

TEST_CASE("http check fails for an unusable target")
{
    Service svc;
    svc.type            = CheckType::Http;
    svc.target          = "";
    svc.port            = 8080;
    svc.timeout         = 1;
    CheckResult const r = check_http(svc);
    CHECK_FALSE(r.success);
    CHECK_FALSE(r.error_message.empty());
}

TEST_CASE("http check fails on a closed port")
{
    Service svc;
    svc.type            = CheckType::Http;
    svc.target          = "http://127.0.0.1:1/";
    svc.method          = "GET";
    svc.timeout         = 1;
    CheckResult const r = check_http(svc);
    CHECK_FALSE(r.success);
    CHECK_FALSE(r.error_message.empty());
}

TEST_CASE("run_check dispatches http checks")
{
    LoopbackServer server(true);
    Service svc;
    svc.type    = CheckType::Http;
    svc.target  = "http://127.0.0.1:" + std::to_string(server.port()) + "/";
    svc.method  = "GET";
    svc.timeout = 2;
    CHECK(run_check(svc).success);
}
