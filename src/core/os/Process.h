// Copyright 2026 Jens A. Koch.
// SPDX-License-Identifier: MIT
// This file is part of jakoch/pinghq.

#pragma once

#include <string>
#include <vector>

// Outcome of a spawned process. `started` is false when the executable could
// not be found or launched; otherwise `exit_code` is the child's exit status
// (128 + signal number when the child was killed by a signal).
struct ProcessResult
{
        bool started  = false;
        int exit_code = -1;
};

// Runs an executable directly, without a shell. `argv[0]` is the program name
// and is resolved through PATH.
ProcessResult run_process(std::vector<std::string> const & argv);

// Runs a command through the platform shell (/bin/sh -c, cmd.exe /c).
// Only for call sites where shell semantics are the documented feature
// (CUSTOM checks, operator-configured alert hooks).
ProcessResult run_shell(std::string const & command);
