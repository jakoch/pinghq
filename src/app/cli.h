// Copyright 2026 Jens A. Koch.
// SPDX-License-Identifier: MIT
// This file is part of jakoch/pinghq.

#pragma once

#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

// Default URL probed when --healthcheck is given without a URL argument.
std::string_view default_healthcheck_url();

// Returns the usage text when -h/--help is present, else std::nullopt.
std::optional<std::string> cli_help_output(std::vector<std::string> const & args);

// Returns the healthcheck URL when --healthcheck is present, in either the
// space-separated or the --healthcheck=URL form: the URL when it starts with
// "http://" or "https://", otherwise default_healthcheck_url().
// Returns std::nullopt when --healthcheck is absent.
std::optional<std::string> cli_healthcheck_url(std::vector<std::string> const & args);

// Returns the exact output for the first recognised version flag in `args`
// (scanned left-to-right), or std::nullopt when there is no version flag.
std::optional<std::string> cli_version_output(std::vector<std::string> const & args);

// Returns the first positional argument, or "./config.json" when none is given.
// Version flags are never treated as a config path.
std::filesystem::path cli_config_path(std::vector<std::string> const & args);
