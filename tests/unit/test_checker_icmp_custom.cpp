// Copyright 2026 Jens A. Koch.
// SPDX-License-Identifier: MIT
// This file is part of jakoch/pinghq.

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <chrono>
#include <filesystem>
#include <string>

#include "core/check/Checker.h"
#include "core/config/Config.h"

TEST_CASE("icmp check never executes shell metacharacters in target")
{
    auto const marker =
        std::filesystem::temp_directory_path() /
        ("pinghq_icmp_injection_marker_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    std::filesystem::remove(marker);
    Service svc;
    svc.type                 = CheckType::Icmp;
    svc.target               = "127.0.0.1; touch " + marker.string();
    svc.timeout              = 1;
    CheckResult const result = check_icmp(svc);
    CHECK_FALSE(result.success);
    CHECK_FALSE(result.error_message.empty());
    CHECK_FALSE(std::filesystem::exists(marker));
}

TEST_CASE("icmp check accepts an IPv6 scope id target")
{
    Service svc;
    svc.type                 = CheckType::Icmp;
    svc.target               = "fe80::1%lo";
    svc.timeout              = 1;
    CheckResult const result = check_icmp(svc);
    // Resolution may fail (link-local may not exist); it must not be rejected
    // as an invalid target.
    CHECK(result.error_message.find("invalid target") == std::string::npos);
}

TEST_CASE("icmp check against localhost")
{
    Service svc;
    svc.type                 = CheckType::Icmp;
    svc.target               = "127.0.0.1";
    svc.timeout              = 2;
    CheckResult const result = check_icmp(svc);
    // Unprivileged ICMP sockets may be unavailable in sandboxed environments.
    if (!result.success && (result.error_message.find("permission denied") != std::string::npos ||
                            result.error_message.find("socket error:") != std::string::npos)) {
        return;
    }
    CHECK(result.success);
}

TEST_CASE("custom check exit codes")
{
    Service ok;
    ok.type   = CheckType::Custom;
    ok.target = "exit 0";
    Service bad;
    bad.type   = CheckType::Custom;
    bad.target = "exit 7";
    CHECK(check_custom(ok).success);
    CHECK_FALSE(check_custom(bad).success);
}

TEST_CASE("run_check dispatches by service type")
{
    Service svc;
    svc.type   = CheckType::Custom;
    svc.target = "exit 0";
    CHECK(run_check(svc).success);
}

TEST_CASE("icmp check fails for an unresolvable target")
{
    // The check reports the failure instead of succeeding, whatever the
    // platform's resolver says about the name.
    Service svc;
    svc.type                 = CheckType::Icmp;
    svc.target               = "nonexistent.invalid";
    svc.timeout              = 1;
    CheckResult const result = check_icmp(svc);
    CHECK_FALSE(result.success);
    CHECK((result.error_message.find("ICMP check failed")) == (0));
    CHECK(result.latency_ms >= 0.0);
}

TEST_CASE("run_check dispatches icmp checks")
{
    Service svc;
    svc.type    = CheckType::Icmp;
    svc.target  = "nonexistent.invalid";
    svc.timeout = 1;
    CHECK_FALSE(run_check(svc).success);
}
