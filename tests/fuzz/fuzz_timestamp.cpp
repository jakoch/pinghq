// Copyright 2026 Jens A. Koch.
// SPDX-License-Identifier: MIT
// This file is part of jakoch/pinghq.

// Fuzz target: parse_utc_timestamp(std::string_view) and
//               parse_analytics_window(from_input, to_input, window, error)
//
// Both lex the fixed UTC timestamp format YYYY-MM-DDTHH:MM:SSZ. The first
// '\n' separates the `from` and `to` arguments of the window parser.

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "core/analytics/Analytics.h"
#include "fuzz_input.h"

extern "C" int LLVMFuzzerTestOneInput(std::uint8_t const * data, std::size_t size)
{
    if (size > pinghq_fuzz::kMaxInputBytes) {
        return 0;
    }
    std::vector<std::string> const fields = pinghq_fuzz::split_fields(data, size, 2);
    (void)parse_utc_timestamp(fields[0]);
    (void)parse_utc_timestamp(fields[1]);

    AnalyticsWindow window;
    std::string error;
    (void)parse_analytics_window(fields[0], fields[1], window, error);
    return 0;
}
