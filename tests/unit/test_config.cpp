// Copyright 2026 Jens A. Koch.
// SPDX-License-Identifier: MIT
// This file is part of jakoch/pinghq.

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include "core/config/Config.h"

namespace
{

    struct TempFileRegistry
    {
            std::vector<std::filesystem::path> paths;

            ~TempFileRegistry()
            {
                for (auto const & path : paths) {
                    std::error_code ec;
                    std::filesystem::remove(path, ec);
                }
            }
    };

    inline TempFileRegistry& temp_file_registry()
    {
        static auto* registry = new TempFileRegistry();
        return *registry;
    }

    std::filesystem::path write_temp_config(std::string_view json)
    {
        static std::atomic<std::uint64_t> counter{0};

        auto const ticks = std::chrono::steady_clock::now().time_since_epoch().count();
        auto const id    = counter.fetch_add(1);
        auto path        = std::filesystem::temp_directory_path() /
                           ("pinghq_config_test_" + std::to_string(ticks) + "_" + std::to_string(id) + ".json");

        std::ofstream out(path, std::ios::binary);
        if (!out) {
            throw std::runtime_error("cannot create temp config file: " + path.string());
        }
        out.write(json.data(), static_cast<std::streamsize>(json.size()));
        out.close();
        if (!out) {
            throw std::runtime_error("cannot write temp config file: " + path.string());
        }
        temp_file_registry().paths.push_back(path);
        return path;
    }

    std::string config_error_message(std::filesystem::path const & p)
    {
        try {
            (void)load_config(p);
        } catch (ConfigError const & error) {
            return error.what();
        }
        return "<no ConfigError thrown>";
    }

} // namespace

TEST_CASE("load_config parses a minimal service and applies defaults")
{
    auto p = write_temp_config(R"({"services":[{"id":"a","name":"A","type":"http","target":"http://127.0.0.1/"}]})");
    Config cfg = load_config(p);
    REQUIRE(cfg.services.size() == 1);
    CHECK((cfg.services[0]->id) == ("a"));
    CHECK(cfg.services[0]->type == CheckType::Http);
    CHECK((cfg.services[0]->method) == ("GET"));
    CHECK((cfg.services[0]->timeout) == (5));
    CHECK((cfg.services[0]->failure_threshold) == (2));
    CHECK((cfg.services[0]->interval) == (60));
    CHECK((cfg.services[0]->port) == (-1));
    CHECK((cfg.worker_threads) == (2));
    CHECK(cfg.max_cycles == std::nullopt);
}

TEST_CASE("load_config reads explicit fields and empty services")
{
    auto p     = write_temp_config(R"({"worker_threads":1,"max_cycles":3,"services":[]})");
    Config cfg = load_config(p);
    CHECK((cfg.worker_threads) == (1));
    CHECK((cfg.max_cycles) == (3));
    CHECK(cfg.services.empty());
}

TEST_CASE("load_config rejects invalid input")
{
    SECTION("malformed JSON")
    {
        auto p = write_temp_config("{not json");
        CHECK_THROWS_AS(load_config(p), ConfigError);
    }
    SECTION("missing required field")
    {
        auto p = write_temp_config(R"({"services":[{"id":"a","type":"http"}]})");
        CHECK_THROWS_AS(load_config(p), ConfigError);
    }
    SECTION("unknown check type")
    {
        auto p = write_temp_config(R"({"services":[{"id":"a","name":"A","type":"udp","target":"x"}]})");
        CHECK_THROWS_AS(load_config(p), ConfigError);
    }
    SECTION("non-positive timeout")
    {
        auto p = write_temp_config(R"({"services":[{"id":"a","name":"A","type":"http","target":"x","timeout":0}]})");
        CHECK_THROWS_AS(load_config(p), ConfigError);
    }
}

TEST_CASE("load_config error messages name the offending field")
{
    struct InvalidConfig
    {
            std::string_view json;
            std::string_view field;
    };
    std::vector<InvalidConfig> const cases = {
        {R"({"services":[{"name":"A","type":"http","target":"x"}]})", "id"},
        {R"({"services":[{"id":"a","type":"http","target":"x"}]})", "name"},
        {R"({"services":[{"id":"a","name":"A","target":"x"}]})", "type"},
        {R"({"services":[{"id":"a","name":"A","type":"http"}]})", "target"},
        {R"({"services":[{"id":"a","name":"A","type":"udp","target":"x"}]})", "type"},
        {R"({"services":[{"id":"a","name":"A","type":"http","target":"x","interval":0}]})", "interval"},
        {R"({"services":[{"id":"a","name":"A","type":"http","target":"x","timeout":0}]})", "timeout"},
        {R"({"services":[{"id":"a","name":"A","type":"http","target":"x","failure_threshold":0}]})",
         "failure_threshold"},
        {R"({"worker_threads":0,"services":[]})", "worker_threads"},
        {R"({"default_interval":0,"services":[]})", "default_interval"},
        {R"({"max_cycles":0,"services":[]})", "max_cycles"},
        {R"({"status_json_path":"","services":[]})", "status_json_path"},
        {R"({"status_html_path":"","services":[]})", "status_html_path"},
        {R"({"data_dir":"","services":[]})", "data_dir"},
        {R"({"services":[{"id":"a","name":"A","type":"http","target":"x","tags":[1]}]})", "tags"},
        {R"({"services":[{"id":"a","name":"A","type":"http","target":"x","expected_status_codes":["200"]}]})",
         "expected_status_codes"},
        {R"({"worker_threads":2})", "services"},
        {R"({not json)", "config"},
    };

    for (auto const & invalid : cases) {
        INFO("offending field: " << invalid.field);
        auto const message = config_error_message(write_temp_config(invalid.json));
        CHECK(message.find(invalid.field) != std::string::npos);
    }
}

TEST_CASE("status report paths round-trip through to_json unchanged")
{
    auto const p        = write_temp_config(R"({"services":[]})");
    Config const first  = load_config(p);
    auto const p2       = write_temp_config(to_json(first, false));
    Config const second = load_config(p2);
    CHECK((second.status_json_path) == (first.status_json_path));
    CHECK((second.status_html_path) == (first.status_html_path));
}

TEST_CASE("load_config parses explicit optional fields")
{
    auto p = write_temp_config(
        R"({"status_json_path":"out.json","status_html_path":"out.html","services":[{"id":"a","name":"A","type":"http","target":"http://127.0.0.1/","method":"HEAD","port":8080,"interval":15,"timeout":9,"failure_threshold":4,"expected_status_codes":[200,301],"tags":["web","api"]}]})");
    Config cfg = load_config(p);
    CHECK((cfg.status_json_path) == ("out.json"));
    CHECK((cfg.status_html_path) == ("out.html"));
    REQUIRE(cfg.services.size() == 1);
    auto const & service = cfg.services[0];
    CHECK((service->id) == ("a"));
    CHECK((service->name) == ("A"));
    CHECK((service->target) == ("http://127.0.0.1/"));
    CHECK(service->type == CheckType::Http);
    CHECK((service->method) == ("HEAD"));
    CHECK((service->port) == (8080));
    CHECK((service->interval) == (15));
    CHECK((service->timeout) == (9));
    CHECK((service->failure_threshold) == (4));
    REQUIRE(service->expected_status_codes.size() == 2);
    CHECK((service->expected_status_codes[0]) == (200));
    CHECK((service->expected_status_codes[1]) == (301));
    REQUIRE(service->tags.size() == 2);
    CHECK((service->tags[0]) == ("web"));
    CHECK((service->tags[1]) == ("api"));
}

TEST_CASE("load_config inherits default_interval when a service omits interval")
{
    auto p = write_temp_config(
        R"({"default_interval":7,"services":[{"id":"a","name":"A","type":"tcp","target":"x"},{"id":"b","name":"B","type":"http","target":"x","interval":9}]})");
    Config cfg = load_config(p);
    CHECK((cfg.default_interval) == (7));
    REQUIRE(cfg.services.size() == 2);
    CHECK((cfg.services[0]->interval) == (7));
    CHECK((cfg.services[1]->interval) == (9));
}

TEST_CASE("load_config accepts explicit empty optional arrays")
{
    auto p = write_temp_config(
        R"({"services":[{"id":"a","name":"A","type":"icmp","target":"127.0.0.1","expected_status_codes":[],"tags":[]}]})");
    Config cfg = load_config(p);
    REQUIRE(cfg.services.size() == 1);
    CHECK(cfg.services[0]->expected_status_codes.empty());
    CHECK(cfg.services[0]->tags.empty());
}

TEST_CASE("web config applies defaults")
{
    auto p     = write_temp_config(R"({"services":[]})");
    Config cfg = load_config(p);
    CHECK_FALSE(cfg.web.enabled);
    CHECK((cfg.web.bind) == ("127.0.0.1"));
    CHECK((cfg.web.port) == (8080));
    CHECK(cfg.web.static_dir.empty());
    CHECK((cfg.web.refresh_seconds) == (0));
}

TEST_CASE("web config reads explicit values")
{
    auto p = write_temp_config(
        R"({"web":{"enabled":true,"bind":"0.0.0.0","port":0,"static_dir":".","refresh_seconds":30},"services":[]})");
    Config cfg = load_config(p);
    CHECK(cfg.web.enabled);
    CHECK((cfg.web.bind) == ("0.0.0.0"));
    CHECK((cfg.web.port) == (0));
    CHECK((cfg.web.static_dir) == ("."));
    CHECK((cfg.web.refresh_seconds) == (30));
}

TEST_CASE("web config rejects invalid values")
{
    SECTION("port above range")
    {
        auto p = write_temp_config(R"({"web":{"port":70000},"services":[]})");
        CHECK_THROWS_AS(load_config(p), ConfigError);
    }
    SECTION("negative port")
    {
        auto p = write_temp_config(R"({"web":{"port":-1},"services":[]})");
        CHECK_THROWS_AS(load_config(p), ConfigError);
    }
    SECTION("negative refresh")
    {
        auto p = write_temp_config(R"({"web":{"refresh_seconds":-5},"services":[]})");
        CHECK_THROWS_AS(load_config(p), ConfigError);
    }
    SECTION("empty bind")
    {
        auto p = write_temp_config(R"({"web":{"bind":""},"services":[]})");
        CHECK_THROWS_AS(load_config(p), ConfigError);
    }
    SECTION("missing static dir")
    {
        auto p = write_temp_config(R"({"web":{"static_dir":"/definitely/not/a/real/dir"},"services":[]})");
        CHECK_THROWS_AS(load_config(p), ConfigError);
    }
    SECTION("static dir is a regular file")
    {
        auto const file = write_temp_config(R"({"services":[]})");
        auto p          = write_temp_config(R"({"web":{"static_dir":")" + file.string() + R"("},"services":[]})");
        CHECK_THROWS_AS(load_config(p), ConfigError);
    }
}

TEST_CASE("allowed origin validation")
{
    SECTION("default is empty")
    {
        Config cfg = load_config(write_temp_config(R"({"services":[]})"));
        CHECK(cfg.web.allowed_origin.empty());
    }
    SECTION("valid origins")
    {
        for (char const * value : {"https://admin.example.com", "http://localhost:8080"}) {
            auto json = std::string(R"({"web":{"allowed_origin":")") + value + R"("},"services":[]})";
            CHECK(load_config(write_temp_config(json)).web.allowed_origin == value);
        }
    }
    SECTION("invalid origins")
    {
        for (char const * value :
             {"*", "admin.example.com", "https://a b", "https://a,b", "https://a\\r\\nX: y", "javascript:alert(1)"}) {
            auto json = std::string(R"({"web":{"allowed_origin":")") + value + R"("},"services":[]})";
            CHECK_THROWS_AS(load_config(write_temp_config(json)), ConfigError);
        }
    }
}

TEST_CASE("alert config defaults")
{
    Config cfg = load_config(write_temp_config(R"({"services":[]})"));
    CHECK_FALSE(cfg.alerts.enabled);
    CHECK(cfg.alerts.webhook_url.empty());
    CHECK(cfg.alerts.on_down);
    CHECK(cfg.alerts.on_recovery);
    CHECK_FALSE(cfg.alerts.on_maintenance);
    CHECK((cfg.alerts.timeout_seconds) == (10));
    CHECK((cfg.alerts.max_retries) == (2));
}

TEST_CASE("alert config reads explicit values")
{
    auto p = write_temp_config(
        R"({"alerts":{"enabled":true,"webhook_url":"https://hooks.example.com/x","on_maintenance":true,"timeout_seconds":5,"max_retries":0},"services":[]})");
    Config cfg = load_config(p);
    CHECK(cfg.alerts.enabled);
    CHECK((cfg.alerts.webhook_url) == ("https://hooks.example.com/x"));
    CHECK(cfg.alerts.on_maintenance);
    CHECK((cfg.alerts.timeout_seconds) == (5));
    CHECK((cfg.alerts.max_retries) == (0));
}

TEST_CASE("alert config accepts valid webhook URLs")
{
    for (char const * url :
         {"https://hooks.example.com/x",
          "http://localhost",
          "https://a.b-c.example.com:443/path/to/x",
          "http://127.0.0.1:8080/hook?a=b&c=d"}) {
        INFO("webhook_url: " << url);
        auto json = std::string(R"({"alerts":{"enabled":true,"webhook_url":")") + url + R"("},"services":[]})";
        CHECK(load_config(write_temp_config(json)).alerts.webhook_url == url);
    }
}

TEST_CASE("alert config rejects unsafe URLs")
{
    for (char const * url :
         {"https://hooks.example.com/x'; touch /tmp/pwn",
          "https://a b/x",
          "ftp://a/x",
          "https://a/x\\nX: y",
          "https://a:70000/x",
          "https://a/*"}) {
        INFO("webhook_url: " << url);
        auto json = std::string(R"({"alerts":{"enabled":true,"webhook_url":")") + url + R"("},"services":[]})";
        CHECK_THROWS_AS(load_config(write_temp_config(json)), ConfigError);
    }
    SECTION("enabled without any channel")
    {
        CHECK_THROWS_AS(load_config(write_temp_config(R"({"alerts":{"enabled":true},"services":[]})")), ConfigError);
    }
    SECTION("enabled with email channel but no webhook")
    {
        CHECK_NOTHROW(load_config(write_temp_config(
            R"({"alerts":{"enabled":true,"email":{"enabled":true,"smtp_url":"smtp://127.0.0.1:25","from":"a@b.c","to":"d@e.f"}},"services":[]})")));
    }
    SECTION("url without enabled")
    {
        CHECK_THROWS_AS(
            load_config(write_temp_config(R"({"alerts":{"webhook_url":"https://a/x"},"services":[]})")), ConfigError);
    }
    SECTION("out of range")
    {
        CHECK_THROWS_AS(
            load_config(write_temp_config(R"({"alerts":{"timeout_seconds":0},"services":[]})")), ConfigError);
        CHECK_THROWS_AS(
            load_config(write_temp_config(R"({"alerts":{"timeout_seconds":301},"services":[]})")), ConfigError);
        CHECK_THROWS_AS(load_config(write_temp_config(R"({"alerts":{"max_retries":9},"services":[]})")), ConfigError);
        CHECK_THROWS_AS(load_config(write_temp_config(R"({"alerts":{"max_retries":-1},"services":[]})")), ConfigError);
    }
}

TEST_CASE("alert config errors name the offending field")
{
    struct InvalidAlertConfig
    {
            std::string_view json;
            std::string_view field;
    };
    std::vector<InvalidAlertConfig> const cases = {
        {R"({"alerts":"yes","services":[]})", "alerts"},
        {R"({"alerts":{"enabled":true},"services":[]})", "alerts.webhook_url"},
        {R"({"alerts":{"webhook_url":"ftp://a/x"},"services":[]})", "alerts.webhook_url"},
        {R"({"alerts":{"webhook_url":"https://a:70000/x"},"services":[]})", "alerts.webhook_url"},
        {R"({"alerts":{"timeout_seconds":0},"services":[]})", "alerts.timeout_seconds"},
        {R"({"alerts":{"timeout_seconds":301},"services":[]})", "alerts.timeout_seconds"},
        {R"({"alerts":{"max_retries":6},"services":[]})", "alerts.max_retries"},
        {R"({"alerts":{"enabled":"yes"},"services":[]})", "alerts.enabled"},
    };

    for (auto const & invalid : cases) {
        INFO("offending field: " << invalid.field);
        auto const message = config_error_message(write_temp_config(invalid.json));
        CHECK(message.find(invalid.field) != std::string::npos);
    }
}

TEST_CASE("email config defaults and explicit values")
{
    Config cfg = load_config(write_temp_config(R"({"services":[]})"));
    CHECK_FALSE(cfg.alerts.email.enabled);
    CHECK_FALSE(cfg.alerts.email.starttls);
    CHECK(cfg.alerts.email.smtp_url.empty());
    CHECK(cfg.alerts.email.from.empty());
    CHECK(cfg.alerts.email.to.empty());
    CHECK(cfg.alerts.email.username.empty());
    CHECK(cfg.alerts.email.password.empty());

    Config full = load_config(write_temp_config(
        R"({"alerts":{"enabled":true,"email":{"enabled":true,"starttls":true,"smtp_url":"smtps://smtp.example.com:465","from":"pinghq@example.com","to":"ops@example.com","username":"u","password":"p"}},"services":[]})"));
    CHECK(full.alerts.email.enabled);
    CHECK(full.alerts.email.starttls);
    CHECK((full.alerts.email.smtp_url) == ("smtps://smtp.example.com:465"));
    CHECK((full.alerts.email.from) == ("pinghq@example.com"));
    CHECK((full.alerts.email.to) == ("ops@example.com"));
    CHECK((full.alerts.email.username) == ("u"));
    CHECK((full.alerts.email.password) == ("p"));
}

TEST_CASE("email config validation")
{
    SECTION("email enabled requires alerts enabled")
    {
        CHECK_THROWS_AS(
            load_config(write_temp_config(
                R"({"alerts":{"email":{"enabled":true,"smtp_url":"smtp://x","from":"a@b.c","to":"d@e.f"}},"services":[]})")),
            ConfigError);
    }
    SECTION("missing fields")
    {
        CHECK_THROWS_AS(
            load_config(write_temp_config(R"({"alerts":{"enabled":true,"email":{"enabled":true}},"services":[]})")),
            ConfigError);
    }
    SECTION("bad address")
    {
        CHECK_THROWS_AS(
            load_config(write_temp_config(
                R"({"alerts":{"enabled":true,"email":{"enabled":true,"smtp_url":"smtp://x","from":"bad","to":"d@e.f"}},"services":[]})")),
            ConfigError);
        CHECK_THROWS_AS(
            load_config(write_temp_config(
                R"({"alerts":{"enabled":true,"email":{"enabled":true,"smtp_url":"smtp://x","from":"a@b.c","to":"bad"}},"services":[]})")),
            ConfigError);
    }
    SECTION("auth both or neither")
    {
        CHECK_THROWS_AS(
            load_config(write_temp_config(
                R"({"alerts":{"enabled":true,"email":{"enabled":true,"smtp_url":"smtp://x","from":"a@b.c","to":"d@e.f","username":"u"}},"services":[]})")),
            ConfigError);
        CHECK_THROWS_AS(
            load_config(write_temp_config(
                R"({"alerts":{"enabled":true,"email":{"enabled":true,"smtp_url":"smtp://x","from":"a@b.c","to":"d@e.f","password":"p"}},"services":[]})")),
            ConfigError);
        CHECK_NOTHROW(load_config(write_temp_config(
            R"({"alerts":{"enabled":true,"email":{"enabled":true,"smtp_url":"smtp://x","from":"a@b.c","to":"d@e.f","username":"u","password":"p"}},"services":[]})")));
    }
    SECTION("email-only is valid")
    {
        CHECK_NOTHROW(load_config(write_temp_config(
            R"({"alerts":{"enabled":true,"email":{"enabled":true,"smtp_url":"smtp://127.0.0.1:25","from":"a@b.c","to":"d@e.f"}},"services":[]})")));
    }
    SECTION("invalid smtp url")
    {
        for (char const * url :
             {"ftp://x",
              "https://x",
              "smtp://x/path",
              "smtp://x:70000",
              "smtp://a b",
              "smtp://x'; touch /tmp/pwn",
              "smtp://x:25?a=b"}) {
            INFO("smtp_url: " << url);
            auto json = std::string(R"({"alerts":{"enabled":true,"email":{"enabled":true,"smtp_url":")") + url +
                        R"(","from":"a@b.c","to":"d@e.f"}},"services":[]})";
            CHECK_THROWS_AS(load_config(write_temp_config(json)), ConfigError);
        }
    }
    SECTION("disabled email ignores other email fields")
    {
        CHECK_NOTHROW(load_config(write_temp_config(
            R"({"alerts":{"email":{"starttls":true,"smtp_url":"bad","from":"bad","to":"bad","username":"u","password":""}},"services":[]})")));
    }
    SECTION("forbidden characters in credentials")
    {
        for (char const * value : {R"("u\nX")", R"("u\rX")", R"("u\"X")", R"("u\\X")"}) {
            INFO("username: " << value);
            auto json =
                std::string(
                    R"({"alerts":{"enabled":true,"email":{"enabled":true,"smtp_url":"smtp://x","from":"a@b.c","to":"d@e.f","username":")") +
                value + R"(","password":"p"}},"services":[]})";
            CHECK_THROWS_AS(load_config(write_temp_config(json)), ConfigError);
        }
    }
}

TEST_CASE("email config errors name the offending field")
{
    struct InvalidEmailConfig
    {
            std::string_view json;
            std::string_view field;
    };
    std::vector<InvalidEmailConfig> const cases = {
        {R"({"alerts":{"email":"yes"},"services":[]})", "alerts.email"},
        {R"({"alerts":{"email":{"enabled":"yes"}},"services":[]})", "alerts.email.enabled"},
        {R"({"alerts":{"email":{"enabled":true}},"services":[]})", "alerts.email.enabled"},
        {R"({"alerts":{"enabled":true,"email":{"enabled":true,"from":"a@b.c","to":"d@e.f"}},"services":[]})",
         "alerts.email.smtp_url"},
        {R"({"alerts":{"enabled":true,"email":{"enabled":true,"smtp_url":"ftp://x","from":"a@b.c","to":"d@e.f"}},"services":[]})",
         "alerts.email.smtp_url"},
        {R"({"alerts":{"enabled":true,"email":{"enabled":true,"smtp_url":"smtp://x:70000","from":"a@b.c","to":"d@e.f"}},"services":[]})",
         "alerts.email.smtp_url"},
        {R"({"alerts":{"enabled":true,"email":{"enabled":true,"smtp_url":"smtp://x","to":"d@e.f"}},"services":[]})",
         "alerts.email.from"},
        {R"({"alerts":{"enabled":true,"email":{"enabled":true,"smtp_url":"smtp://x","from":"bad","to":"d@e.f"}},"services":[]})",
         "alerts.email.from"},
        {R"({"alerts":{"enabled":true,"email":{"enabled":true,"smtp_url":"smtp://x","from":"a@b.c"}},"services":[]})",
         "alerts.email.to"},
        {R"({"alerts":{"enabled":true,"email":{"enabled":true,"smtp_url":"smtp://x","from":"a@b.c","to":"d@e.f","username":"u"}},"services":[]})",
         "alerts.email.password"},
        {R"({"alerts":{"enabled":true,"email":{"enabled":true,"smtp_url":"smtp://x","from":"a@b.c","to":"d@e.f","password":"p"}},"services":[]})",
         "alerts.email.username"},
        {R"({"alerts":{"enabled":true,"email":{"enabled":true,"smtp_url":"smtp://x","from":"a@b.c","to":"d@e.f","username":"u\nX","password":"p"}},"services":[]})",
         "alerts.email.username"},
    };

    for (auto const & invalid : cases) {
        INFO("offending field: " << invalid.field);
        auto const message = config_error_message(write_temp_config(invalid.json));
        CHECK(message.find(invalid.field) != std::string::npos);
    }
}

TEST_CASE("incident config defaults")
{
    auto p     = write_temp_config(R"({"services":[]})");
    Config cfg = load_config(p);
    CHECK((cfg.data_dir) == ("./data"));
    CHECK_FALSE(cfg.web.secure_cookies);
}

TEST_CASE("incident config explicit values")
{
    auto p     = write_temp_config(R"({"data_dir":"/tmp/pinhq-data","web":{"secure_cookies":true},"services":[]})");
    Config cfg = load_config(p);
    CHECK((cfg.data_dir) == ("/tmp/pinhq-data"));
    CHECK(cfg.web.secure_cookies);
}

TEST_CASE("incident config rejects empty data dir")
{
    auto p = write_temp_config(R"({"data_dir":"","services":[]})");
    CHECK_THROWS_AS(load_config(p), ConfigError);
}

// ---------------------------------------------------------------------------
// ensure_config_exists (first-init config creation)
// ---------------------------------------------------------------------------

namespace
{

    struct TempDirRegistry
    {
            std::vector<std::filesystem::path> dirs;

            ~TempDirRegistry()
            {
                for (auto const & dir : dirs) {
                    std::error_code ec;
                    std::filesystem::remove_all(dir, ec);
                }
            }
    };

    inline TempDirRegistry& temp_dir_registry()
    {
        static auto* registry = new TempDirRegistry();
        return *registry;
    }

    std::filesystem::path make_temp_dir()
    {
        static std::atomic<std::uint64_t> counter{0};

        auto const ticks = std::chrono::steady_clock::now().time_since_epoch().count();
        auto const id    = counter.fetch_add(1);
        auto dir         = std::filesystem::temp_directory_path() /
                           ("pinghq_config_dir_test_" + std::to_string(ticks) + "_" + std::to_string(id));

        std::error_code ec;
        if (!std::filesystem::create_directories(dir, ec) && ec) {
            throw std::runtime_error("cannot create temp dir: " + dir.string());
        }
        temp_dir_registry().dirs.push_back(dir);
        return dir;
    }

    std::string read_bytes(std::filesystem::path const & p)
    {
        std::ifstream in(p, std::ios::binary);
        std::ostringstream out;
        out << in.rdbuf();
        return out.str();
    }

    // The exact skeleton pinghq writes on first init.
    inline std::string const & expected_skeleton()
    {
        static auto const * skeleton = new std::string("{\"services\": []}\n");
        return *skeleton;
    }

} // namespace

TEST_CASE("ensure_config_exists creates a minimal valid config when missing")
{
    auto const dir = make_temp_dir();
    auto const p   = dir / "config.json";

    CHECK_FALSE(std::filesystem::exists(p));
    CHECK(ensure_config_exists(p));
    CHECK(std::filesystem::exists(p));

    CHECK(read_bytes(p) == expected_skeleton());

    Config cfg = load_config(p);
    CHECK(cfg.services.empty());
    CHECK((cfg.data_dir) == ("./data"));
    CHECK((cfg.worker_threads) == (2));
    CHECK((cfg.default_interval) == (60));
    CHECK((cfg.status_json_path) == ("status.json"));
    CHECK((cfg.status_html_path) == ("status.html"));
    CHECK_FALSE(cfg.web.enabled);
    CHECK_FALSE(cfg.alerts.enabled);
    CHECK_FALSE(cfg.max_cycles.has_value());
}

TEST_CASE("ensure_config_exists does not overwrite an existing valid file")
{
    auto const dir             = make_temp_dir();
    auto const p               = dir / "config.json";
    std::string const original = R"({"services":[],"worker_threads":7})";
    {
        std::ofstream out(p, std::ios::binary);
        out << original;
    }

    CHECK_FALSE(ensure_config_exists(p));
    CHECK(read_bytes(p) == original);
    CHECK((load_config(p).worker_threads) == (7));
}

TEST_CASE("ensure_config_exists does not overwrite a malformed existing file")
{
    auto const dir             = make_temp_dir();
    auto const p               = dir / "config.json";
    std::string const original = "this is not json {";
    {
        std::ofstream out(p, std::ios::binary);
        out << original;
    }

    CHECK_FALSE(ensure_config_exists(p));
    CHECK(read_bytes(p) == original);
    CHECK_THROWS_AS(load_config(p), ConfigError);
}

TEST_CASE("ensure_config_exists does not overwrite an empty existing file")
{
    auto const dir = make_temp_dir();
    auto const p   = dir / "config.json";
    {
        std::ofstream out(p, std::ios::binary);
    }

    CHECK(std::filesystem::exists(p));
    CHECK_FALSE(ensure_config_exists(p));
    CHECK(read_bytes(p).empty());
    CHECK_THROWS_AS(load_config(p), ConfigError);
}

TEST_CASE("ensure_config_exists returns false when path already exists as a directory")
{
    auto const dir = make_temp_dir();
    auto const p   = dir / "config.json";
    std::error_code ec;
    std::filesystem::create_directories(p, ec);

    CHECK(std::filesystem::is_directory(p));
    CHECK_FALSE(ensure_config_exists(p));
    CHECK(std::filesystem::is_directory(p));
}

TEST_CASE("ensure_config_exists throws ConfigError when parent directory is missing")
{
    auto const dir = make_temp_dir();
    auto const p   = dir / "no_such_subdir" / "config.json";

    CHECK_THROWS_AS(ensure_config_exists(p), ConfigError);
    CHECK_FALSE(std::filesystem::exists(p));
}

TEST_CASE("ensure_config_exists second call does not clobber created file")
{
    auto const dir = make_temp_dir();
    auto const p   = dir / "config.json";

    CHECK(ensure_config_exists(p));
    std::string const created = read_bytes(p);
    CHECK(created == expected_skeleton());

    CHECK_FALSE(ensure_config_exists(p));
    // cppcheck-suppress knownConditionTrueFalse
    CHECK(read_bytes(p) == created);
}

TEST_CASE("ensure_config_exists returns false when path is a dangling symlink")
{
#if !defined(_WIN32)
    auto const dir    = make_temp_dir();
    auto const p      = dir / "config.json";
    auto const target = dir / "no_such_target.json";
    std::error_code ec;
    std::filesystem::create_symlink(target, p, ec);
    REQUIRE_FALSE(ec);

    // The link itself exists even though its target does not.
    CHECK(std::filesystem::is_symlink(std::filesystem::symlink_status(p)));
    CHECK_FALSE(std::filesystem::exists(p)); // dangling

    CHECK_FALSE(ensure_config_exists(p));
    CHECK(std::filesystem::is_symlink(std::filesystem::symlink_status(p)));
    CHECK_THROWS_AS(load_config(p), ConfigError);
#endif
}

TEST_CASE("load_config applies flap defaults")
{
    auto p     = write_temp_config(R"({"services":[]})");
    Config cfg = load_config(p);
    CHECK(cfg.flap.enabled);
    CHECK((cfg.flap.window_seconds) == (900));
    CHECK((cfg.flap.start_threshold) == (3));
    CHECK((cfg.flap.stability_seconds) == (600));
}

TEST_CASE("load_config parses explicit flap settings")
{
    auto p = write_temp_config(
        R"({"flap":{"enabled":false,"window_seconds":120,"start_threshold":4,"stability_seconds":300},"services":[]})");
    Config cfg = load_config(p);
    CHECK_FALSE(cfg.flap.enabled);
    CHECK((cfg.flap.window_seconds) == (120));
    CHECK((cfg.flap.start_threshold) == (4));
    CHECK((cfg.flap.stability_seconds) == (300));
}

TEST_CASE("load_config rejects invalid flap settings")
{
    struct InvalidFlap
    {
            std::string_view json;
            std::string_view field;
    };
    std::vector<InvalidFlap> const cases = {
        {R"({"flap":1,"services":[]})", "flap"},
        {R"({"flap":{"enabled":"yes"},"services":[]})", "flap.enabled"},
        {R"({"flap":{"window_seconds":0},"services":[]})", "flap.window_seconds"},
        {R"({"flap":{"window_seconds":86401},"services":[]})", "flap.window_seconds"},
        {R"({"flap":{"start_threshold":1},"services":[]})", "flap.start_threshold"},
        {R"({"flap":{"start_threshold":17},"services":[]})", "flap.start_threshold"},
        {R"({"flap":{"stability_seconds":0},"services":[]})", "flap.stability_seconds"},
        {R"({"flap":{"stability_seconds":86401},"services":[]})", "flap.stability_seconds"},
    };
    for (auto const & invalid : cases) {
        INFO("offending field: " << invalid.field);
        auto const message = config_error_message(write_temp_config(invalid.json));
        CHECK(message.find(invalid.field) != std::string::npos);
    }
}

TEST_CASE("load_config applies incident retention defaults")
{
    auto p     = write_temp_config(R"({"services":[]})");
    Config cfg = load_config(p);
    CHECK((cfg.incidents.incident_retention_days) == (90));
    CHECK((cfg.incidents.max_closed_incidents) == (1000));
    CHECK((cfg.incidents.cleanup_interval_seconds) == (3600));
}

TEST_CASE("load_config parses incident retention")
{
    auto p = write_temp_config(
        R"({"incidents":{"incident_retention_days":30,"max_closed_incidents":50,"cleanup_interval_seconds":60},"services":[]})");
    Config cfg = load_config(p);
    CHECK((cfg.incidents.incident_retention_days) == (30));
    CHECK((cfg.incidents.max_closed_incidents) == (50));
    CHECK((cfg.incidents.cleanup_interval_seconds) == (60));
}

TEST_CASE("load_config rejects invalid incident retention")
{
    std::vector<std::string> const cases = {
        R"({"incidents":1,"services":[]})",
        R"({"incidents":{"incident_retention_days":-1},"services":[]})",
        R"({"incidents":{"incident_retention_days":36501},"services":[]})",
        R"({"incidents":{"max_closed_incidents":-1},"services":[]})",
        R"({"incidents":{"max_closed_incidents":1000001},"services":[]})",
        R"({"incidents":{"cleanup_interval_seconds":0},"services":[]})",
        R"({"incidents":{"cleanup_interval_seconds":86401},"services":[]})",
    };
    for (auto const & json : cases) {
        auto const msg = config_error_message(write_temp_config(json));
        CHECK(msg.find("incidents") != std::string::npos);
    }
}

TEST_CASE("service maintenance flag defaults to false")
{
    auto p     = write_temp_config(R"({"services":[{"id":"a","name":"A","type":"custom","target":"exit 0"}]})");
    Config cfg = load_config(p);
    REQUIRE(cfg.services.size() == 1);
    CHECK_FALSE(cfg.services[0]->maintenance);
    CHECK_FALSE(cfg.services[0]->is_in_maintenance);
    CHECK_FALSE(cfg.services[0]->incident_maintenance);
}

TEST_CASE("service maintenance true sets effective maintenance")
{
    auto p = write_temp_config(
        R"({"services":[{"id":"a","name":"A","type":"custom","target":"exit 0","maintenance":true}]})");
    Config cfg = load_config(p);
    REQUIRE(cfg.services.size() == 1);
    CHECK(cfg.services[0]->maintenance);
    CHECK(cfg.services[0]->is_in_maintenance);
}

TEST_CASE("service maintenance explicit false")
{
    auto p = write_temp_config(
        R"({"services":[{"id":"a","name":"A","type":"custom","target":"exit 0","maintenance":false}]})");
    Config cfg = load_config(p);
    CHECK_FALSE(cfg.services[0]->maintenance);
    CHECK_FALSE(cfg.services[0]->is_in_maintenance);
}

TEST_CASE("service maintenance invalid type is rejected")
{
    auto p = write_temp_config(
        R"({"services":[{"id":"a","name":"A","type":"custom","target":"exit 0","maintenance":"yes"}]})");
    auto const msg = config_error_message(p);
    CHECK(msg.find("maintenance") != std::string::npos);
}

TEST_CASE("load_config applies history defaults")
{
    auto p     = write_temp_config(R"({"services":[]})");
    Config cfg = load_config(p);
    CHECK((cfg.history.check_history_retention_days) == (90));
    CHECK((cfg.history.max_check_results) == (100000));
    CHECK((cfg.history.cleanup_interval_seconds) == (3600));
}
TEST_CASE("load_config parses history")
{
    auto p = write_temp_config(
        R"({"history":{"check_history_retention_days":30,"max_check_results":50,"cleanup_interval_seconds":60},"services":[]})");
    Config cfg = load_config(p);
    CHECK((cfg.history.check_history_retention_days) == (30));
    CHECK((cfg.history.max_check_results) == (50));
    CHECK((cfg.history.cleanup_interval_seconds) == (60));
}
TEST_CASE("history zero disables limits")
{
    auto p = write_temp_config(R"({"history":{"check_history_retention_days":0,"max_check_results":0},"services":[]})");
    Config cfg = load_config(p);
    CHECK((cfg.history.check_history_retention_days) == (0));
    CHECK((cfg.history.max_check_results) == (0));
}
TEST_CASE("load_config rejects invalid history")
{
    for (auto json :
         {R"({"history":1,"services":[]})",
          R"({"history":{"check_history_retention_days":-1},"services":[]})",
          R"({"history":{"check_history_retention_days":36501},"services":[]})",
          R"({"history":{"max_check_results":-1},"services":[]})",
          R"({"history":{"max_check_results":100000001},"services":[]})",
          R"({"history":{"cleanup_interval_seconds":0},"services":[]})",
          R"({"history":{"cleanup_interval_seconds":86401},"services":[]})",
          R"({"history":{"max_check_results":"x"},"services":[]})"}) {
        auto const msg = config_error_message(write_temp_config(json));
        CHECK(msg.find("history") != std::string::npos);
    }
}

TEST_CASE("load_config rejects malformed section shapes and auth values")
{
    auto load = [](std::string_view json) {
        return load_config(write_temp_config(json));
    };

    SECTION("web section is not an object")
    {
        CHECK_THROWS_AS(load(R"({"web":[],"services":[]})"), ConfigError);
    }
    SECTION("auth section is not an object")
    {
        CHECK_THROWS_AS(load(R"({"auth":5,"services":[]})"), ConfigError);
    }
    SECTION("oidc providers are not an array")
    {
        CHECK_THROWS_AS(load(R"({"auth":{"oidc_providers":5},"services":[]})"), ConfigError);
    }
    SECTION("oidc provider entry is not an object")
    {
        CHECK_THROWS_AS(load(R"({"auth":{"oidc_providers":[5]},"services":[]})"), ConfigError);
    }
    SECTION("oidc scopes are not an array")
    {
        CHECK_THROWS_AS(
            load(
                R"({"auth":{"oidc_providers":[{"issuer":"https://a.example","client_id":"i","client_secret":"s","scopes":5}]},"services":[]})"),
            ConfigError);
    }
    SECTION("issuer is not a string")
    {
        CHECK_THROWS_AS(
            load(R"({"auth":{"oidc_providers":[{"issuer":5,"client_id":"i","client_secret":"s"}]},"services":[]})"),
            ConfigError);
    }
    SECTION("issuer has no scheme")
    {
        CHECK_THROWS_AS(
            load(
                R"({"auth":{"oidc_providers":[{"issuer":"accounts.google.com","client_id":"i","client_secret":"s"}]},"services":[]})"),
            ConfigError);
    }
    SECTION("issuer has no host")
    {
        CHECK_THROWS_AS(
            load(
                R"({"auth":{"oidc_providers":[{"issuer":"http://","client_id":"i","client_secret":"s"}]},"services":[]})"),
            ConfigError);
    }
    SECTION("bracketed ipv6 loopback issuer is accepted")
    {
        CHECK(
            (load(
                 R"({"auth":{"oidc_providers":[{"issuer":"http://[::1]:9000","client_id":"i","client_secret":"s"}]},"services":[]})")
                 .auth.oidc_providers.size()) == (1));
    }
    SECTION("trusted proxies are not an array")
    {
        CHECK_THROWS_AS(load(R"({"auth":{"trusted_proxies":5},"services":[]})"), ConfigError);
    }
    SECTION("trusted proxy octet is out of range")
    {
        CHECK_THROWS_AS(load(R"({"auth":{"trusted_proxies":["300.1.1.1/8"]},"services":[]})"), ConfigError);
    }
    SECTION("trusted proxy prefix is out of range")
    {
        CHECK_THROWS_AS(load(R"({"auth":{"trusted_proxies":["10.0.0.0/40"]},"services":[]})"), ConfigError);
    }
    SECTION("github provider is not an object")
    {
        CHECK_THROWS_AS(load(R"({"auth":{"github_provider":5},"services":[]})"), ConfigError);
    }
    SECTION("github provider misses client_secret")
    {
        CHECK_THROWS_AS(load(R"({"auth":{"github_provider":{"client_id":"i"}},"services":[]})"), ConfigError);
    }
    SECTION("external base url has no host")
    {
        CHECK_THROWS_AS(load(R"({"auth":{"external_base_url":"https://"},"services":[]})"), ConfigError);
    }
    SECTION("services is not an array")
    {
        CHECK_THROWS_AS(load(R"({"services":5})"), ConfigError);
    }
    SECTION("service entry is not an object")
    {
        CHECK_THROWS_AS(load(R"({"services":[5]})"), ConfigError);
    }
    SECTION("history section is not an object")
    {
        CHECK_THROWS_AS(load(R"({"history":5,"services":[]})"), ConfigError);
    }
    SECTION("incidents section is not an object")
    {
        CHECK_THROWS_AS(load(R"({"incidents":5,"services":[]})"), ConfigError);
    }
    SECTION("flap section is not an object")
    {
        CHECK_THROWS_AS(load(R"({"flap":5,"services":[]})"), ConfigError);
    }
    SECTION("alerts section is not an object")
    {
        CHECK_THROWS_AS(load(R"({"alerts":5,"services":[]})"), ConfigError);
    }
    SECTION("email section is not an object")
    {
        CHECK_THROWS_AS(load(R"({"alerts":{"email":5},"services":[]})"), ConfigError);
    }
    SECTION("integer field overflows")
    {
        CHECK_THROWS_AS(load(R"({"worker_threads":99999999999999,"services":[]})"), ConfigError);
    }
}
