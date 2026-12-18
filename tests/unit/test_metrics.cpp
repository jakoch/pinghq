// Copyright 2026 Jens A. Koch.
// SPDX-License-Identifier: MIT
// This file is part of jakoch/pinghq.

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <memory>
#include <string>

#include "core/config/Config.h"
#include "core/status/MetricsRenderer.h"
#include "core/storage/Storage.h"

TEST_CASE("metrics render aggregate and per-service lines")
{
    Storage s;
    auto up          = std::make_shared<Service>();
    up->id           = "a";
    up->status       = ServiceStatus::Up;
    up->latency_ms   = 12.3;
    auto down        = std::make_shared<Service>();
    down->id         = "b\"\\c";
    down->status     = ServiceStatus::Down;
    down->latency_ms = 4.0;
    auto unknown     = std::make_shared<Service>();
    unknown->id      = "c";
    s.set_services({up, down, unknown});

    auto text = render_metrics(s);
    CHECK(text.find("pinghq_services_total 3\n") != std::string::npos);
    CHECK(text.find("pinghq_services_up 1\n") != std::string::npos);
    CHECK(text.find("pinghq_services_down 1\n") != std::string::npos);
    CHECK(text.find("pinghq_services_unknown 1\n") != std::string::npos);
    CHECK(text.find("pinghq_service_latency_ms{id=\"a\"} 12.300\n") != std::string::npos);
    CHECK(text.find("pinghq_service_up{id=\"b\\\"\\\\c\"} 0\n") != std::string::npos);
    CHECK(text.find("pinghq_service_latency_ms{id=\"c\"} 0.000\n") != std::string::npos);
}

TEST_CASE("metrics escape label values")
{
    Storage s;
    auto svc    = std::make_shared<Service>();
    svc->id     = "a\"b\\c\nd";
    svc->status = ServiceStatus::Up;
    s.set_services({svc});
    auto text = render_metrics(s);
    CHECK(text.find("pinghq_service_up{id=\"a\\\"b\\\\c\\nd\"} 1\n") != std::string::npos);
}

TEST_CASE("metrics handle an empty service list")
{
    Storage s;
    auto text = render_metrics(s);
    // No service lines or timestamps: pin the complete preamble and line order.
    CHECK(
        (text) == ("# HELP pinghq_services_total Number of configured services\n"
                   "# TYPE pinghq_services_total gauge\n"
                   "pinghq_services_total 0\n"
                   "# HELP pinghq_services_up Services currently up\n"
                   "# TYPE pinghq_services_up gauge\n"
                   "pinghq_services_up 0\n"
                   "# HELP pinghq_services_down Services currently down\n"
                   "# TYPE pinghq_services_down gauge\n"
                   "pinghq_services_down 0\n"
                   "# HELP pinghq_services_unknown Services not yet checked\n"
                   "# TYPE pinghq_services_unknown gauge\n"
                   "pinghq_services_unknown 0\n"
                   "# HELP pinghq_service_up Per-service up state\n"
                   "# TYPE pinghq_service_up gauge\n"
                   "# HELP pinghq_service_flapping Per-service flapping state\n"
                   "# TYPE pinghq_service_flapping gauge\n"
                   "# HELP pinghq_service_latency_ms Last check latency in milliseconds\n"
                   "# TYPE pinghq_service_latency_ms gauge\n"));
}

TEST_CASE("metrics expose the flapping modifier")
{
    Storage s;
    auto flapping         = std::make_shared<Service>();
    flapping->id          = "a";
    flapping->status      = ServiceStatus::Up;
    flapping->is_flapping = true;
    auto stable           = std::make_shared<Service>();
    stable->id            = "b";
    stable->status        = ServiceStatus::Down;
    s.set_services({flapping, stable});

    auto const text = render_metrics(s);
    CHECK(text.find("# TYPE pinghq_service_flapping gauge") != std::string::npos);
    CHECK(text.find("pinghq_service_flapping{id=\"a\"} 1\n") != std::string::npos);
    CHECK(text.find("pinghq_service_flapping{id=\"b\"} 0\n") != std::string::npos);
}
