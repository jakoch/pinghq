// Copyright 2026 Jens A. Koch.
// SPDX-License-Identifier: MIT
// This file is part of jakoch/pinghq.

#include <catch2/catch_test_macros.hpp>

#include <string>

#include "core/log/SecurityLog.h"

TEST_CASE("security events format every field on one line")
{
    SecurityEvent const event{"login", "failure", "admin", "203.0.113.7", "POST /login"};
    std::string const line = format_security_event(event);
    CHECK((line.at(19)) == ('Z')); // UTC timestamp prefix
    CHECK(
        line.find("pinghq security event=login outcome=failure actor=admin ip=203.0.113.7 detail=POST /login") !=
        std::string::npos);
    CHECK(line.find('\n') == std::string::npos);
}

TEST_CASE("security event fields cannot forge lines")
{
    std::string const long_detail(300, 'x');
    SecurityEvent const event{"login", "failure", "bad\r\nforged=line", "1.2.3.4", long_detail};
    std::string const line = format_security_event(event);
    CHECK(line.find('\r') == std::string::npos);
    CHECK(line.find('\n') == std::string::npos);
    // Control characters become spaces, so the payload stays inside the field.
    CHECK(line.find("actor=bad  forged=line") != std::string::npos);
    // Each field is capped at 200 bytes.
    CHECK(line.find(std::string(200, 'x')) != std::string::npos);
    CHECK(line.find(std::string(201, 'x')) == std::string::npos);
}

TEST_CASE("empty security event fields are omitted")
{
    SecurityEvent const event{"logout", "success", "", "", ""};
    std::string const line = format_security_event(event);
    CHECK(line.find("event=logout outcome=success") != std::string::npos);
    CHECK(line.find("actor=") == std::string::npos);
    CHECK(line.find("ip=") == std::string::npos);
    CHECK(line.find("detail=") == std::string::npos);
}
