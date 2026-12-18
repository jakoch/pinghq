// Copyright 2026 Jens A. Koch.
// SPDX-License-Identifier: MIT
// This file is part of jakoch/pinghq.

#include <catch2/catch_test_macros.hpp>

#include "core/os/Process.h"

TEST_CASE("run_process reports a missing executable")
{
    ProcessResult const result = run_process({"pinghq-command-that-does-not-exist"});
    CHECK_FALSE(result.started);
    CHECK((result.exit_code) == (-1));
}

TEST_CASE("run_shell propagates exit codes")
{
    ProcessResult const ok = run_shell("exit 0");
    CHECK(ok.started);
    CHECK((ok.exit_code) == (0));

    ProcessResult const failed = run_shell("exit 7");
    CHECK(failed.started);
    CHECK((failed.exit_code) == (7));
}

TEST_CASE("run_process executes without a shell")
{
#ifdef _WIN32
    ProcessResult const result = run_process({"cmd.exe", "/d", "/s", "/c", "exit 3"});
#else
    ProcessResult const result = run_process({"/bin/sh", "-c", "exit 3"});
#endif
    CHECK(result.started);
    CHECK((result.exit_code) == (3));
}

TEST_CASE("run_process rejects an empty argv")
{
    ProcessResult const result = run_process({});
    CHECK_FALSE(result.started);
}
