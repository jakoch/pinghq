// Copyright 2026 Jens A. Koch.
// SPDX-License-Identifier: MIT
// This file is part of jakoch/pinghq.

// Fuzz target: Config load_config(std::filesystem::path const &)
//
// load_config() is the JSON document parser and validator for config.json: it
// walks every section (services, web, auth, alerts, history, incidents, flap)
// with simdjson and runs all range/shape checks. The fuzz input is written to
// a temp file because the public API takes a path.

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <random>
#include <string>

#include "core/config/Config.h"
#include "fuzz_input.h"

extern "C" int LLVMFuzzerTestOneInput(std::uint8_t const * data, std::size_t size)
{
    if (size > pinghq_fuzz::kMaxInputBytes) {
        return 0;
    }

    // One file per process: libFuzzer runs many inputs in the same process.
    static std::filesystem::path const input_path = [] {
        std::random_device random;
        return std::filesystem::temp_directory_path() / ("pinghq_fuzz_config_" + std::to_string(random()) + ".json");
    }();

    {
        std::ofstream out(input_path, std::ios::binary | std::ios::trunc);
        if (!out) {
            return 0;
        }
        out.write(reinterpret_cast<char const *>(data), static_cast<std::streamsize>(size));
    }

    try {
        (void)load_config(input_path);
    } catch (ConfigError const &) {
        // Most inputs are rejected; that is the expected outcome, not a bug.
    }

    std::error_code ec;
    std::filesystem::remove(input_path, ec);
    return 0;
}
