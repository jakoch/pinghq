// Copyright 2026 Jens A. Koch.
// SPDX-License-Identifier: MIT
// This file is part of jakoch/pinghq.

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

#include <simdjson.h>

#include "app/cli.h"
#include "version.h"

namespace
{

    struct FlagCase
    {
            std::string_view flag;
            std::string expected;
    };

    // Built independently of app_version::get_buildinfo() so the " | " separators
    // are pinned by the test itself.
    std::string expected_buildinfo()
    {
        return std::string(app_version::binary_name) + " " + std::string(app_version::get_version()) +
               " | compiler=" + std::string(app_version::compiler_id) + "-" +
               std::string(app_version::compiler_version) + " | system=" + std::string(app_version::system_name) +
               " | built=" + std::string(app_version::build_date);
    }

    std::string json_string_value(simdjson::ondemand::object& object, std::string_view key)
    {
        auto value = object[key].get_string();
        if (value.error() != simdjson::SUCCESS) {
            return {};
        }
        return std::string(value.value());
    }

} // namespace

TEST_CASE("version flags produce exact strings for all ten spellings")
{
    std::string const version        = app_version::get_version();
    std::string const version_json   = std::string(app_version::get_version_json());
    std::string const buildinfo      = expected_buildinfo();
    std::string const buildinfo_json = std::string(app_version::get_buildinfo_json());

    std::vector<FlagCase> const cases = {
        {"-v", "pinghq " + version},
        {"--version", "pinghq " + version},
        {"-Vo", version},
        {"--version-only", version},
        {"-Vj", version_json},
        {"--version-json", version_json},
        {"-Vb", buildinfo},
        {"--version-buildinfo", buildinfo},
        {"-Vbj", buildinfo_json},
        {"--version-buildinfo-json", buildinfo_json},
    };

    for (auto const & test_case : cases) {
        INFO("flag: " << test_case.flag);
        auto const output = cli_version_output({std::string(test_case.flag)});
        REQUIRE(output.has_value());
        CHECK(*output == test_case.expected);
    }

    CHECK_FALSE(cli_version_output({"other"}).has_value());
}

TEST_CASE("version buildinfo string pins exact separators")
{
    CHECK(cli_version_output({"-Vb"}) == expected_buildinfo());
}

TEST_CASE("version buildinfo JSON pins the complete six-key set and values")
{
    auto const output = cli_version_output({"-Vbj"});
    REQUIRE(output.has_value());

    auto padded        = simdjson::padded_string(*output);
    auto parser        = simdjson::ondemand::parser{};
    auto document      = parser.iterate(padded);
    auto object_result = document.get_object();
    REQUIRE(object_result.error() == simdjson::SUCCESS);
    auto& object = object_result.value();

    CHECK((object.count_fields().value()) == (6));
    CHECK(json_string_value(object, "name") == app_version::name);
    CHECK(json_string_value(object, "version") == app_version::get_version());
    CHECK(json_string_value(object, "compiler") == app_version::compiler_id);
    CHECK(json_string_value(object, "compiler_version") == app_version::compiler_version);
    CHECK(json_string_value(object, "system") == app_version::system_name);
    CHECK(json_string_value(object, "build_date") == app_version::build_date);
}

TEST_CASE("first recognized flag wins and config path defaults")
{
    CHECK(cli_version_output({"-Vo", "-Vj"}) == std::string(app_version::get_version()));
    CHECK(cli_config_path({}) == std::filesystem::path("./config.json"));
    CHECK(cli_config_path({"my.json"}) == std::filesystem::path("my.json"));
}

TEST_CASE("help wins over other arguments")
{
    CHECK(cli_help_output({"--help", "--healthcheck"}).has_value());
    CHECK(cli_help_output({"--healthcheck", "--help"}).has_value());
    CHECK(cli_help_output({"-h", "config.json"}).has_value());
    CHECK_FALSE(cli_help_output({"config.json"}).has_value());
    CHECK(cli_help_output({"-h"}).value().find("--healthcheck") != std::string::npos);
    CHECK(cli_help_output({"-h"}).value().find(std::string(default_healthcheck_url())) != std::string::npos);
}

TEST_CASE("healthcheck argument parsing")
{
    std::string const default_url{default_healthcheck_url()};
    CHECK_FALSE(cli_healthcheck_url({"config.json"}).has_value());
    CHECK((cli_healthcheck_url({"--healthcheck"}).value()) == (default_url));
    CHECK(
        (cli_healthcheck_url({"--healthcheck", "http://example.com/status"}).value()) == ("http://example.com/status"));
    // A following non-URL argument is not consumed.
    CHECK((cli_healthcheck_url({"--healthcheck", "config.json"}).value()) == (default_url));
}

TEST_CASE("healthcheck accepts the equals form")
{
    std::string const default_url{default_healthcheck_url()};
    CHECK((cli_healthcheck_url({"--healthcheck=http://example.com/status"}).value()) == ("http://example.com/status"));
    CHECK(
        (cli_healthcheck_url({"--healthcheck=https://example.com/status"}).value()) == ("https://example.com/status"));
    CHECK((cli_healthcheck_url({"--healthcheck=localhost:8080"}).value()) == (default_url));
    // The equals form is a flag, never a config path.
    CHECK(cli_config_path({"--healthcheck=localhost:8080"}) == std::filesystem::path("./config.json"));
}
