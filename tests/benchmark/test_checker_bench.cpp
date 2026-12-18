// Copyright 2026 Jens A. Koch.
// SPDX-License-Identifier: MIT
// This file is part of jakoch/pinghq.

#include <catch2/benchmark/catch_benchmark.hpp>
#include <catch2/catch_test_macros.hpp>

#include <string>

#include "core/check/Checker.h"
#include "core/config/Config.h"

TEST_CASE("custom check process overhead", "[benchmark]")
{
    Service service;
    service.type    = CheckType::Custom;
    service.target  = "exit 0";
    service.timeout = 5;

    // Measures fork/exec + wait for one trivial command, not the command itself.
    BENCHMARK("run 'exit 0'")
    {
        return check_custom(service).success;
    };
}

TEST_CASE("tcp connect overhead on loopback", "[benchmark]")
{
    // A closed port still exercises URL parsing and the connect attempt.
    Service service;
    service.type    = CheckType::Tcp;
    service.target  = "127.0.0.1";
    service.port    = 1;
    service.timeout = 1;

    BENCHMARK("connect to a closed loopback port")
    {
        return check_tcp(service).success;
    };
}
