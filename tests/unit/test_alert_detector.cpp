// Copyright 2026 Jens A. Koch.
// SPDX-License-Identifier: MIT
// This file is part of jakoch/pinghq.

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <memory>
#include <string>
#include <unordered_map>

#include "core/alert/AlertDetector.h"
#include "core/config/Config.h"
#include "core/storage/Storage.h"

namespace
{

    AlertConfig detector_config(bool on_maintenance = false)
    {
        AlertConfig cfg;
        cfg.enabled        = true;
        cfg.on_maintenance = on_maintenance;
        return cfg;
    }

    bool looks_like_utc_timestamp(std::string const & value)
    {
        if (value.size() != 20 || value.back() != 'Z') {
            return false;
        }
        for (std::size_t i = 0; i < value.size(); ++i) {
            if (i == 4 || i == 7) {
                if (value[i] != '-') {
                    return false;
                }
            } else if (i == 10) {
                if (value[i] != 'T') {
                    return false;
                }
            } else if (i == 13 || i == 16) {
                if (value[i] != ':') {
                    return false;
                }
            } else if (i + 1 == value.size()) {
                if (value[i] != 'Z') {
                    return false;
                }
            } else if (value[i] < '0' || value[i] > '9') {
                return false;
            }
        }
        return true;
    }

} // namespace

TEST_CASE("detector emits once per transition")
{
    Storage s;
    auto svc    = std::make_shared<Service>();
    svc->id     = "a";
    svc->name   = "A";
    svc->status = ServiceStatus::Up;
    s.set_services({svc});
    auto const cfg = detector_config();
    std::unordered_map<std::string, std::string> last;
    CHECK(detect_transitions(s, last, cfg).empty()); // seed
    CHECK(detect_transitions(s, last, cfg).empty()); // no change
    svc->status = ServiceStatus::Down;
    auto events = detect_transitions(s, last, cfg);
    REQUIRE(events.size() == 1);
    CHECK((events[0].previous_state) == ("up"));
    CHECK((events[0].current_state) == ("down"));
    CHECK((events[0].service_id) == ("a"));
    CHECK(detect_transitions(s, last, cfg).empty()); // dedup
    svc->status = ServiceStatus::Up;
    events      = detect_transitions(s, last, cfg);
    REQUIRE(events.size() == 1);
    CHECK((events[0].current_state) == ("up"));
}

TEST_CASE("detector sees maintenance state")
{
    Storage s;
    auto svc    = std::make_shared<Service>();
    svc->id     = "m";
    svc->status = ServiceStatus::Up;
    s.set_services({svc});
    auto const cfg = detector_config(true);
    std::unordered_map<std::string, std::string> last;
    (void)detect_transitions(s, last, cfg);
    svc->is_in_maintenance = true; // no revision bump, as incidents do
    auto events            = detect_transitions(s, last, cfg);
    REQUIRE(events.size() == 1);
    CHECK((events[0].current_state) == ("maintenance"));
    svc->is_in_maintenance = false;
    events                 = detect_transitions(s, last, cfg);
    REQUIRE(events.size() == 1);
    CHECK((events[0].previous_state) == ("maintenance"));
    CHECK((events[0].current_state) == ("up"));
}

TEST_CASE("detector skips startup recovery and honors switches")
{
    Storage s;
    auto svc    = std::make_shared<Service>();
    svc->id     = "u";
    svc->status = ServiceStatus::Down;
    s.set_services({svc});
    auto cfg        = detector_config();
    cfg.on_recovery = false;
    std::unordered_map<std::string, std::string> last;
    (void)detect_transitions(s, last, cfg);
    svc->status = ServiceStatus::Up;
    CHECK(detect_transitions(s, last, cfg).empty()); // recovery disabled

    // The remembered state still advances, so a later down event is detected.
    svc->status = ServiceStatus::Down;
    auto events = detect_transitions(s, last, cfg);
    REQUIRE(events.size() == 1);
    CHECK((events[0].previous_state) == ("up"));
    CHECK((events[0].current_state) == ("down"));
}

TEST_CASE("detector emits recovery only for down to up")
{
    Storage s;
    auto svc    = std::make_shared<Service>();
    svc->id     = "r";
    svc->status = ServiceStatus::Down;
    s.set_services({svc});
    auto const cfg = detector_config(); // on_recovery enabled
    std::unordered_map<std::string, std::string> last;
    (void)detect_transitions(s, last, cfg); // seed down

    svc->status = ServiceStatus::Unknown;
    CHECK(detect_transitions(s, last, cfg).empty()); // down -> unknown is silent

    svc->status = ServiceStatus::Down;
    CHECK(detect_transitions(s, last, cfg).empty()); // unknown -> down warm-up

    svc->status       = ServiceStatus::Up;
    auto const events = detect_transitions(s, last, cfg);
    REQUIRE(events.size() == 1);
    CHECK((events[0].previous_state) == ("down"));
    CHECK((events[0].current_state) == ("up"));
}

TEST_CASE("detector stays silent for unknown and maintenance switches")
{
    Storage s;
    auto svc    = std::make_shared<Service>();
    svc->id     = "x";
    svc->status = ServiceStatus::Unknown;
    s.set_services({svc});
    auto cfg           = detector_config();
    cfg.on_maintenance = true;
    std::unordered_map<std::string, std::string> last;
    (void)detect_transitions(s, last, cfg); // seed unknown
    svc->status = ServiceStatus::Up;
    CHECK(detect_transitions(s, last, cfg).empty()); // startup warm-up

    cfg.on_down = false;
    svc->status = ServiceStatus::Down;
    CHECK(detect_transitions(s, last, cfg).empty()); // down disabled
    cfg.on_down            = true;
    cfg.on_maintenance     = false;
    svc->status            = ServiceStatus::Up;
    svc->is_in_maintenance = true;
    CHECK(detect_transitions(s, last, cfg).empty()); // maintenance disabled
}

TEST_CASE("detector copies snapshot fields into each event")
{
    Storage s;
    auto svc    = std::make_shared<Service>();
    svc->id     = "copy";
    svc->name   = "Copy Me";
    svc->status = ServiceStatus::Up;
    s.set_services({svc});
    auto const cfg = detector_config();
    std::unordered_map<std::string, std::string> last;
    (void)detect_transitions(s, last, cfg);
    svc->latency_ms    = 12.25;
    svc->error_message = "boom";
    svc->status        = ServiceStatus::Down;
    auto const events  = detect_transitions(s, last, cfg);
    REQUIRE(events.size() == 1);
    CHECK((events[0].service_id) == ("copy"));
    CHECK((events[0].service_name) == ("Copy Me"));
    CHECK((events[0].previous_state) == ("up"));
    CHECK((events[0].current_state) == ("down"));
    CHECK((events[0].error_message) == ("boom"));
    CHECK(events[0].latency_ms == 12.25);
    CHECK(looks_like_utc_timestamp(events[0].timestamp));
}

TEST_CASE("config maintenance parity: no spurious transition, on_maintenance gates")
{
    Storage s;
    auto svc               = std::make_shared<Service>();
    svc->id                = "a";
    svc->maintenance       = true;
    svc->is_in_maintenance = true; // effective before detection
    svc->status            = ServiceStatus::Up;
    s.set_services({svc});

    std::unordered_map<std::string, std::string> state;
    auto cfg = detector_config(true);
    // first observation seeds silently (already maintenance)
    CHECK(detect_transitions(s, state, cfg).empty());
    // underlying check flips up/down but maintenance wins -> no spurious up/down, no extra
    svc->status = ServiceStatus::Down;
    CHECK(detect_transitions(s, state, cfg).empty());
    svc->status = ServiceStatus::Up;
    CHECK(detect_transitions(s, state, cfg).empty());
    CHECK((state["a"]) == ("maintenance"));
}

TEST_CASE("config maintenance honors on_maintenance=false")
{
    Storage s;
    auto svc    = std::make_shared<Service>();
    svc->id     = "a";
    svc->status = ServiceStatus::Up;
    s.set_services({svc});
    std::unordered_map<std::string, std::string> state;
    auto cfg = detector_config(false);
    (void)detect_transitions(s, state, cfg); // seed
    svc->maintenance       = true;
    svc->is_in_maintenance = true;
    CHECK(detect_transitions(s, state, cfg).empty()); // on_maintenance=false suppresses
}

TEST_CASE("config maintenance enter/leave emits when on_maintenance=true")
{
    Storage s;
    auto svc    = std::make_shared<Service>();
    svc->id     = "a";
    svc->status = ServiceStatus::Up;
    s.set_services({svc});
    std::unordered_map<std::string, std::string> state;
    auto cfg = detector_config(true);
    (void)detect_transitions(s, state, cfg); // seed up
    svc->maintenance       = true;
    svc->is_in_maintenance = true;
    auto enter             = detect_transitions(s, state, cfg);
    REQUIRE(enter.size() == 1);
    CHECK((enter[0].current_state) == ("maintenance"));
    // close incident doesn't clear config maintenance (modeled effective state stays)
    svc->incident_maintenance = false;
    svc->is_in_maintenance    = svc->maintenance;
    CHECK(detect_transitions(s, state, cfg).empty());
}
