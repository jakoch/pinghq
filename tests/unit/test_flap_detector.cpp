// Copyright 2026 Jens A. Koch.
// SPDX-License-Identifier: MIT
// This file is part of jakoch/pinghq.

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <chrono>
#include <cstdint>
#include <string>
#include <utility>

#include "core/alert/FlapDetector.h"
#include "core/config/Config.h"
#include "core/config/Service.h"
#include "core/storage/Storage.h"

namespace
{

    using Clock = std::chrono::steady_clock;

    FlapConfig test_config()
    {
        FlapConfig cfg;
        cfg.enabled           = true;
        cfg.window_seconds    = 900;
        cfg.start_threshold   = 3;
        cfg.stability_seconds = 600;
        return cfg;
    }

    ServiceSnapshot snap(std::string id, ServiceStatus status, std::uint64_t revision)
    {
        ServiceSnapshot s;
        s.id              = std::move(id);
        s.name            = "Service";
        s.status          = status;
        s.status_revision = revision;
        return s;
    }

} // namespace

TEST_CASE("flap detector seeds the first observation")
{
    FlapDetector d(test_config());
    auto const base = Clock::time_point{};
    CHECK(d.observe({snap("a", ServiceStatus::Up, 0)}, base).empty());
    CHECK_FALSE(d.is_flapping("a"));
}

TEST_CASE("flap detector ignores manual status changes")
{
    FlapDetector d(test_config());
    auto const base = Clock::time_point{};

    CHECK(d.observe({snap("a", ServiceStatus::Up, 0)}, base).empty());
    // Manual incident change: status differs but revision did not advance.
    CHECK(d.observe({snap("a", ServiceStatus::Down, 0)}, base + std::chrono::seconds(10)).empty());
    CHECK_FALSE(d.is_flapping("a"));

    CHECK(d.observe({snap("a", ServiceStatus::Down, 1)}, base + std::chrono::seconds(20)).empty());
    CHECK(d.observe({snap("a", ServiceStatus::Up, 2)}, base + std::chrono::seconds(30)).empty());

    auto const updates = d.observe({snap("a", ServiceStatus::Down, 3)}, base + std::chrono::seconds(40));
    REQUIRE(updates.size() == 1);
    CHECK(updates[0].kind == FlapUpdateKind::Started);
    CHECK((updates[0].transition_count) == (3));
    // The manual Down at revision 0 was ignored and did not count.
    CHECK(d.is_flapping("a"));
}

TEST_CASE("flap detector enters after the threshold")
{
    FlapDetector d(test_config());
    auto const base = Clock::time_point{};

    CHECK(d.observe({snap("a", ServiceStatus::Up, 0)}, base).empty());
    CHECK(d.observe({snap("a", ServiceStatus::Down, 1)}, base + std::chrono::seconds(10)).empty());
    CHECK(d.observe({snap("a", ServiceStatus::Up, 2)}, base + std::chrono::seconds(20)).empty());

    auto const updates = d.observe({snap("a", ServiceStatus::Down, 3)}, base + std::chrono::seconds(30));
    REQUIRE(updates.size() == 1);
    CHECK(updates[0].kind == FlapUpdateKind::Started);
    CHECK((updates[0].service_id) == ("a"));
    CHECK((updates[0].transition_count) == (3));
    CHECK((updates[0].window_seconds) == (900));
    CHECK(updates[0].status == ServiceStatus::Down);
    CHECK(updates[0].previous_status == ServiceStatus::Up);
    CHECK(d.is_flapping("a"));
}

TEST_CASE("flap detector refreshes the count while flapping")
{
    FlapDetector d(test_config());
    auto const base = Clock::time_point{};

    (void)d.observe({snap("a", ServiceStatus::Up, 0)}, base);
    (void)d.observe({snap("a", ServiceStatus::Down, 1)}, base + std::chrono::seconds(10));
    (void)d.observe({snap("a", ServiceStatus::Up, 2)}, base + std::chrono::seconds(20));
    auto started = d.observe({snap("a", ServiceStatus::Down, 3)}, base + std::chrono::seconds(30));
    REQUIRE(started.size() == 1);

    auto const updates = d.observe({snap("a", ServiceStatus::Up, 4)}, base + std::chrono::seconds(40));
    REQUIRE(updates.size() == 1);
    CHECK(updates[0].kind == FlapUpdateKind::Transition);
    CHECK((updates[0].transition_count) == (4));
    CHECK(d.is_flapping("a"));
}

TEST_CASE("flap detector exits only after stability")
{
    FlapDetector d(test_config());
    auto const base = Clock::time_point{};

    (void)d.observe({snap("a", ServiceStatus::Up, 0)}, base);
    (void)d.observe({snap("a", ServiceStatus::Down, 1)}, base + std::chrono::seconds(10));
    (void)d.observe({snap("a", ServiceStatus::Up, 2)}, base + std::chrono::seconds(20));
    (void)d.observe({snap("a", ServiceStatus::Down, 3)}, base + std::chrono::seconds(30));
    (void)d.observe({snap("a", ServiceStatus::Up, 4)}, base + std::chrono::seconds(40));
    // last transition at +40; stability is 600s

    // Quiet but not long enough: nothing happens.
    CHECK(d.observe({snap("a", ServiceStatus::Up, 4)}, base + std::chrono::seconds(639)).empty());
    CHECK(d.is_flapping("a"));

    auto const updates = d.observe({snap("a", ServiceStatus::Up, 4)}, base + std::chrono::seconds(640));
    REQUIRE(updates.size() == 1);
    CHECK(updates[0].kind == FlapUpdateKind::Stopped);
    CHECK((updates[0].episode_seconds) == (610)); // started +30, stopped +640
    CHECK((updates[0].transition_count) == (4));
    CHECK_FALSE(d.is_flapping("a"));
}

TEST_CASE("flap detector processes a transition at the deadline first")
{
    FlapDetector d(test_config());
    auto const base = Clock::time_point{};

    (void)d.observe({snap("a", ServiceStatus::Up, 0)}, base);
    (void)d.observe({snap("a", ServiceStatus::Down, 1)}, base + std::chrono::seconds(10));
    (void)d.observe({snap("a", ServiceStatus::Up, 2)}, base + std::chrono::seconds(20));
    (void)d.observe({snap("a", ServiceStatus::Down, 3)}, base + std::chrono::seconds(30));
    (void)d.observe({snap("a", ServiceStatus::Up, 4)}, base + std::chrono::seconds(40));
    // last transition at +40, stability 600 => deadline +640; new transition at deadline

    auto const updates = d.observe({snap("a", ServiceStatus::Down, 5)}, base + std::chrono::seconds(640));
    REQUIRE(updates.size() == 1);
    CHECK(updates[0].kind == FlapUpdateKind::Transition);
    CHECK(d.is_flapping("a"));
}

TEST_CASE("flap detector prunes transitions outside the window")
{
    FlapDetector d(test_config());
    auto const base = Clock::time_point{};

    (void)d.observe({snap("a", ServiceStatus::Up, 0)}, base);
    // revision 1 at +0
    (void)d.observe({snap("a", ServiceStatus::Down, 1)}, base + std::chrono::seconds(0));
    (void)d.observe({snap("a", ServiceStatus::Up, 2)}, base + std::chrono::seconds(1000));
    (void)d.observe({snap("a", ServiceStatus::Down, 3)}, base + std::chrono::seconds(1010));
    CHECK_FALSE(d.is_flapping("a"));

    auto const updates = d.observe({snap("a", ServiceStatus::Up, 4)}, base + std::chrono::seconds(1020));
    REQUIRE(updates.size() == 1);
    CHECK(updates[0].kind == FlapUpdateKind::Started);
    CHECK((updates[0].transition_count) == (3)); // only the last three are inside the window
}

TEST_CASE("flap detector clears history when it stops")
{
    FlapDetector d(test_config());
    auto const base = Clock::time_point{};

    (void)d.observe({snap("a", ServiceStatus::Up, 0)}, base);
    (void)d.observe({snap("a", ServiceStatus::Down, 1)}, base + std::chrono::seconds(10));
    (void)d.observe({snap("a", ServiceStatus::Up, 2)}, base + std::chrono::seconds(20));
    (void)d.observe({snap("a", ServiceStatus::Down, 3)}, base + std::chrono::seconds(30));
    // stop after stability
    auto stopped = d.observe({snap("a", ServiceStatus::Down, 3)}, base + std::chrono::seconds(630));
    REQUIRE(stopped.size() == 1);
    REQUIRE(stopped[0].kind == FlapUpdateKind::Stopped);
    CHECK_FALSE(d.is_flapping("a"));

    // one new transition after stopping: ring was cleared, no immediate re-start
    auto const updates = d.observe({snap("a", ServiceStatus::Up, 4)}, base + std::chrono::seconds(640));
    CHECK(updates.empty());
    CHECK_FALSE(d.is_flapping("a"));
}

TEST_CASE("flap detector is silent when disabled")
{
    FlapConfig cfg = test_config();
    cfg.enabled    = false;
    FlapDetector d(cfg);
    auto const base = Clock::time_point{};

    CHECK(d.observe({snap("a", ServiceStatus::Up, 0)}, base).empty());
    CHECK(d.observe({snap("a", ServiceStatus::Down, 1)}, base + std::chrono::seconds(10)).empty());
    CHECK(d.observe({snap("a", ServiceStatus::Up, 2)}, base + std::chrono::seconds(20)).empty());
    CHECK(d.observe({snap("a", ServiceStatus::Down, 3)}, base + std::chrono::seconds(30)).empty());
    CHECK(d.observe({snap("a", ServiceStatus::Up, 4)}, base + std::chrono::seconds(1000)).empty());
    CHECK_FALSE(d.is_flapping("a"));
}

TEST_CASE("flap detector reset clears all state")
{
    FlapDetector d(test_config());
    auto const base = Clock::time_point{};

    (void)d.observe({snap("a", ServiceStatus::Up, 0)}, base);
    (void)d.observe({snap("a", ServiceStatus::Down, 1)}, base + std::chrono::seconds(10));
    (void)d.observe({snap("a", ServiceStatus::Up, 2)}, base + std::chrono::seconds(20));
    (void)d.observe({snap("a", ServiceStatus::Down, 3)}, base + std::chrono::seconds(30));
    REQUIRE(d.is_flapping("a"));

    d.reset();
    CHECK_FALSE(d.is_flapping("a"));

    // seed again, then one transition: no Started
    CHECK(d.observe({snap("a", ServiceStatus::Up, 4)}, base + std::chrono::seconds(40)).empty());
    CHECK(d.observe({snap("a", ServiceStatus::Down, 5)}, base + std::chrono::seconds(50)).empty());
    CHECK_FALSE(d.is_flapping("a"));
}

TEST_CASE("flap counting ignores maintenance")
{
    FlapDetector d(test_config());
    auto const base     = Clock::time_point{};
    auto a              = snap("a", ServiceStatus::Up, 0);
    a.is_in_maintenance = true; // effective maintenance doesn't suppress flap counting
    (void)d.observe({a}, base);
    auto dn              = snap("a", ServiceStatus::Down, 1);
    dn.is_in_maintenance = true;
    (void)d.observe({dn}, base + std::chrono::seconds(10));
    auto up              = snap("a", ServiceStatus::Up, 2);
    up.is_in_maintenance = true;
    (void)d.observe({up}, base + std::chrono::seconds(20));
    auto dn2              = snap("a", ServiceStatus::Down, 3);
    dn2.is_in_maintenance = true;
    auto const updates    = d.observe({dn2}, base + std::chrono::seconds(30));
    REQUIRE(updates.size() == 1);
    CHECK(updates[0].kind == FlapUpdateKind::Started);
    CHECK(d.is_flapping("a"));
}
