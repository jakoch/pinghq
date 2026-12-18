// SPDX-License-Identifier: MIT
// SPDX-FileCopyrightText: Jens A. Koch.
// This file is part of jakoch/pinghq.

#include "app/cli.h"

#include <algorithm>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "version.h"

namespace
{

    bool is_version_flag(std::string_view arg) noexcept
    {
        return arg == "-v" || arg == "--version" || arg == "-Vo" || arg == "--version-only" || arg == "-Vj" ||
               arg == "--version-json" || arg == "-Vb" || arg == "--version-buildinfo" || arg == "-Vbj" ||
               arg == "--version-buildinfo-json";
    }

} // namespace

std::string_view default_healthcheck_url()
{
    return "http://127.0.0.1:8080/api/status";
}

std::optional<std::string> cli_help_output(std::vector<std::string> const & args)
{
    auto const has_help = std::ranges::any_of(args, [](std::string const & arg) {
        return arg == "-h" || arg == "--help";
    });
    if (!has_help) {
        return std::nullopt;
    }
    return std::string{R"(Usage: pinghq [options] [config.json]

Options:
  --healthcheck [url]             Probe the status endpoint and exit
                                  (default: )"} +
           std::string(default_healthcheck_url()) + R"(
  -h, --help                      Show this help and exit
  -v, --version                   Show name and version
  -Vo, --version-only             Show version only
  -Vj, --version-json             Show version as JSON
  -Vb, --version-buildinfo        Show build information
  -Vbj, --version-buildinfo-json  Show build information as JSON

Arguments:
  config.json                     Path to the configuration file (default: ./config.json)
)";
}

std::optional<std::string> cli_healthcheck_url(std::vector<std::string> const & args)
{
    auto const is_url = [](std::string const & value) {
        return value.starts_with("http://") || value.starts_with("https://");
    };
    constexpr std::string_view flag = "--healthcheck";
    for (auto it = args.begin(); it != args.end(); ++it) {
        if (*it == flag) {
            auto const next = it + 1;
            if (next != args.end() && is_url(*next)) {
                return *next;
            }
            return std::string{default_healthcheck_url()};
        }
        constexpr std::string_view equals_form = "--healthcheck=";
        if (it->starts_with(equals_form)) {
            std::string value = it->substr(equals_form.size());
            if (is_url(value)) {
                return value;
            }
            return std::string{default_healthcheck_url()};
        }
    }
    return std::nullopt;
}

std::optional<std::string> cli_version_output(std::vector<std::string> const & args)
{
    for (auto const & arg : args) {
        if (arg == "-v" || arg == "--version") {
            return std::string(app_version::name) + " " + app_version::get_version();
        }
        if (arg == "-Vo" || arg == "--version-only") {
            return app_version::get_version();
        }
        if (arg == "-Vj" || arg == "--version-json") {
            return std::string(app_version::get_version_json());
        }
        if (arg == "-Vb" || arg == "--version-buildinfo") {
            return app_version::get_buildinfo();
        }
        if (arg == "-Vbj" || arg == "--version-buildinfo-json") {
            return std::string(app_version::get_buildinfo_json());
        }
    }
    return std::nullopt;
}

std::filesystem::path cli_config_path(std::vector<std::string> const & args)
{
    auto const it = std::ranges::find_if(args, [](std::string const & arg) {
        // --healthcheck=... carries an optional URL, never a config path.
        return !is_version_flag(arg) && !arg.starts_with("--healthcheck=");
    });
    if (it != args.end()) {
        return {*it};
    }
    return {"./config.json"};
}
