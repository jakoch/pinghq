// Copyright 2026 Jens A. Koch.
// SPDX-License-Identifier: MIT
// This file is part of jakoch/pinghq.

// Fuzz target: cli_version_output(std::vector<std::string> const &) and
//               cli_config_path(std::vector<std::string> const &)
//
// Both scan argv left to right for version flags and the first positional
// argument. The fuzz input is split at NUL bytes into argv entries.

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "app/cli.h"
#include "fuzz_input.h"

extern "C" int LLVMFuzzerTestOneInput(std::uint8_t const * data, std::size_t size)
{
    if (size > pinghq_fuzz::kMaxInputBytes) {
        return 0;
    }
    // argv strings cannot contain NUL, so NUL is an unambiguous separator.
    std::vector<std::string> const args = pinghq_fuzz::split_fields(data, size, 16, '\0');
    (void)cli_version_output(args);
    (void)cli_config_path(args);
    return 0;
}
