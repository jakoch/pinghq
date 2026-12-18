// Copyright 2026 Jens A. Koch.
// SPDX-License-Identifier: MIT
// This file is part of jakoch/pinghq.

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <memory>
#include <string>

#include "core/check/CheckResult.h"
#include "core/config/Config.h"
#include "core/status/StatusRenderer.h"
#include "core/storage/Storage.h"

TEST_CASE("storage snapshot returns plain values")
{
    Storage s;
    auto svc  = std::make_shared<Service>();
    svc->id   = "a";
    svc->name = "A";
    s.set_services({svc});
    auto snap = s.snapshot();
    REQUIRE(snap.size() == 1);
    CHECK((snap[0].id) == ("a"));
    CHECK((snap[0].name) == ("A"));
    CHECK(snap[0].status == ServiceStatus::Unknown);
    CHECK_FALSE(snap[0].last_checked.has_value());
    CHECK((s.revision()) == (0));
}

TEST_CASE("storage status state machine")
{
    Storage s;
    auto svc               = std::make_shared<Service>();
    svc->failure_threshold = 2;
    s.set_services({svc});

    CheckResult fail{false, 0, 10.0, "timeout"}, ok{true, 200, 5.0, ""};
    s.commit(*svc, fail);
    CHECK(svc->status == ServiceStatus::Unknown); // one failure is not enough
    CHECK((svc->consecutive_failures) == (1));
    CHECK((svc->error_message) == ("timeout"));
    CHECK(svc->latency_ms == 10.0);
    CHECK(svc->last_checked.has_value());
    CHECK((svc->last_checked->size()) == (20)); // YYYY-MM-DDTHH:MM:SSZ

    s.commit(*svc, fail);
    CHECK(svc->status == ServiceStatus::Down);
    CHECK((s.revision()) == (2));

    s.commit(*svc, ok);
    CHECK(svc->status == ServiceStatus::Up); // one success recovers
    CHECK((svc->consecutive_failures) == (0));
    CHECK((svc->consecutive_successes) == (1));
    CHECK(svc->error_message.empty());
    CHECK(svc->latency_ms == 5.0);
    CHECK((s.revision()) == (3));

    auto const snap = s.snapshot();
    REQUIRE(snap.size() == 1);
    CHECK(snap[0].status == ServiceStatus::Up);
    CHECK((snap[0].consecutive_failures) == (0));
    CHECK(snap[0].latency_ms == 5.0);
    CHECK(snap[0].error_message.empty());
}

TEST_CASE("CheckResult is compact and default-constructed")
{
    // The payload is the error string plus 16 bytes (bool, int, double,
    // padding). Expressed relative to std::string: MSVC's debug STL adds a
    // container proxy pointer that libstdc++ does not have.
    CHECK((sizeof(CheckResult)) == (sizeof(std::string) + 16));
    CheckResult r;
    CHECK_FALSE(r.success);
    CHECK(r.latency_ms == 0.0);
    CHECK(r.error_message.empty());
    CHECK((r.status_code) == (0));
}

TEST_CASE("last_checked is inline no-heap optional array, output unchanged")
{
    CHECK(sizeof(LastChecked) < sizeof(std::string));
    Storage s;
    auto svc  = std::make_shared<Service>();
    svc->id   = "a";
    svc->name = "A";
    s.set_services({svc});

    // unset -> no value + JSON null + &mdash;
    CHECK_FALSE(s.snapshot()[0].last_checked.has_value());
    CHECK_FALSE(s.snapshot()[0].last_checked.has_value());
    auto before = StatusRenderer().render_json(s);
    CHECK(before.find("\"last_checked\": null") != std::string::npos);

    CheckResult ok{true, 200, 1.0, ""};
    s.commit(*svc, ok);
    auto snap = s.snapshot();
    REQUIRE(snap[0].last_checked.has_value());
    CHECK((snap[0].last_checked->size()) == (20)); // YYYY-MM-DDTHH:MM:SSZ
    // snapshot stays plain copyable
    ServiceSnapshot copy = snap[0];
    CHECK(copy.last_checked.has_value() == snap[0].last_checked.has_value());

    auto after = StatusRenderer().render_json(s);
    auto pos   = after.find("\"last_checked\": \"");
    REQUIRE(pos != std::string::npos);
    CHECK((after.substr(pos + 16, 20 + 1).size()) == (21)); // `"<20 chars>"`
}

TEST_CASE("ServiceSnapshot is copyable")
{
    ServiceSnapshot a;
    ServiceSnapshot b = a;
    CHECK(b.last_checked.has_value() == a.last_checked.has_value());
}

TEST_CASE("status_revision counts only check-driven status changes")
{
    Storage s;
    auto svc               = std::make_shared<Service>();
    svc->failure_threshold = 2;
    s.set_services({svc});

    CheckResult fail{false, 0, 10.0, "timeout"}, ok{true, 200, 5.0, ""};
    s.commit(*svc, fail); // Unknown stays Unknown
    CHECK((svc->status_revision) == (0));

    s.commit(*svc, fail); // Unknown -> Down
    CHECK(svc->status == ServiceStatus::Down);
    CHECK((svc->status_revision) == (1));

    s.commit(*svc, ok); // Down -> Up
    CHECK(svc->status == ServiceStatus::Up);
    CHECK((svc->status_revision) == (2));

    s.commit(*svc, ok); // Up -> Up
    CHECK((svc->status_revision) == (2));

    svc->status_before_incident = svc->status; // incident freezes display status
    s.commit(*svc, fail);
    s.commit(*svc, fail);
    CHECK(svc->status == ServiceStatus::Up);
    CHECK((svc->status_revision) == (2));
}

TEST_CASE("storage flap state is a separate modifier")
{
    Storage s;
    auto svc = std::make_shared<Service>();
    svc->id  = "a";
    s.set_services({svc});

    s.set_flap_state("a", true, 3);
    CHECK(svc->is_flapping);
    CHECK((svc->flap_transition_count) == (3));
    REQUIRE(svc->flap_started_at.has_value());
    CHECK((svc->flap_started_at->size()) == (20));
    CHECK((s.revision()) == (1));
    auto const started_at = svc->flap_started_at;

    s.set_flap_state("a", true, 3); // unchanged
    CHECK((s.revision()) == (1));

    s.set_flap_state("a", true, 4); // count refresh
    CHECK((svc->flap_transition_count) == (4));
    CHECK(svc->flap_started_at.value() == started_at.value());
    CHECK((s.revision()) == (2));

    s.set_flap_state("a", false, 0);
    CHECK_FALSE(svc->is_flapping);
    CHECK((svc->flap_transition_count) == (0));
    CHECK_FALSE(svc->flap_started_at.has_value());
    CHECK((s.revision()) == (3));

    s.set_flap_state("missing", true, 1); // unknown id is a no-op
    CHECK((s.revision()) == (3));
}

TEST_CASE("snapshot copies flap modifier fields")
{
    Storage s;
    auto svc = std::make_shared<Service>();
    svc->id  = "a";
    s.set_services({svc});
    svc->is_flapping           = true;
    svc->flap_transition_count = 5;
    svc->status_revision       = 7;
    auto const snap            = s.snapshot();
    REQUIRE(snap.size() == 1);
    CHECK(snap[0].is_flapping);
    CHECK((snap[0].flap_transition_count) == (5));
    CHECK((snap[0].status_revision) == (7));
}

TEST_CASE("packed members and uint8_t enums shrink Service and ServiceSnapshot")
{
    CHECK((sizeof(CheckType)) == (1));
    CHECK((sizeof(ServiceStatus)) == (1));
    // Bounds are relative to std::mutex: its size differs per platform
    // (40 bytes on Linux x64, 48 on ARM64, 80 on Windows).
    // MSVC's debug STL also stores a container proxy pointer in every
    // container, which the libstdc++ layout does not have.
#if defined(_MSC_VER) && defined(_ITERATOR_DEBUG_LEVEL) && _ITERATOR_DEBUG_LEVEL > 0
    constexpr std::size_t kDebugSlack = 64;
#else
    constexpr std::size_t kDebugSlack = 0;
#endif
    CHECK((sizeof(Service) - sizeof(std::mutex)) < (312 + kDebugSlack)); // strictly smaller than current
    CHECK((sizeof(ServiceSnapshot)) < (312 + kDebugSlack));              // strictly smaller than current
    CHECK((alignof(Service)) == (alignof(std::mutex)));                  // std::mutex alignment preserved
}
