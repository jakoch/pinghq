// Copyright 2026 Jens A. Koch.
// SPDX-License-Identifier: MIT
// This file is part of jakoch/pinghq.

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include <simdjson.h>

#include "core/config/Config.h"
#include "core/incident/IncidentManager.h"
#include "core/status/StatusRenderer.h"
#include "core/storage/Storage.h"

namespace
{

    std::filesystem::path unique_temp_path(std::string_view extension)
    {
        static std::atomic<std::uint64_t> counter{0};
        auto const ticks = std::chrono::steady_clock::now().time_since_epoch().count();
        return std::filesystem::temp_directory_path() / ("pinghq_renderer_test_" + std::to_string(ticks) + "_" +
                                                         std::to_string(counter.fetch_add(1)) + std::string(extension));
    }

} // namespace

TEST_CASE("renderer escapes dynamic text")
{
    Storage s;
    auto svc    = std::make_shared<Service>();
    svc->id     = "x\"y";
    svc->name   = "<script>alert(&)</script>";
    svc->status = ServiceStatus::Up;
    svc->tags   = {"a&b"};
    // Non-ASCII and control characters must survive JSON round-tripping and
    // must not turn the HTML page into executable markup.
    svc->error_message = "na\u00efve\t<\u65e5\u672c>";
    s.set_services({svc});

    auto json    = StatusRenderer{}.render_json(s);
    auto parsed  = simdjson::ondemand::parser{};
    auto doc     = parsed.iterate(json);
    auto service = doc["services"].at(std::size_t{0});
    auto name    = std::string_view(service["name"].get_string().value());
    CHECK((name) == ("<script>alert(&)</script>"));
    auto id = std::string_view(service["id"].get_string().value());
    CHECK((id) == ("x\"y"));
    auto error = std::string_view(service["error_message"].get_string().value());
    CHECK(error == svc->error_message);
    auto tag = std::string_view(service["tags"].at(std::size_t{0}).get_string().value());
    CHECK((tag) == ("a&b"));

    auto html = StatusRenderer{}.render_html(s);
    CHECK(html.find("<script>") == std::string::npos);
    CHECK(html.find("&lt;script&gt;") != std::string::npos);
    CHECK(html.find("&amp;") != std::string::npos);
    CHECK(html.find("na\u00efve\t<") == std::string::npos);
    CHECK(html.find("na\u00efve\t&lt;") != std::string::npos);
}

TEST_CASE("renderer escapes incident data")
{
    Storage s;
    auto svc    = std::make_shared<Service>();
    svc->id     = "web";
    svc->name   = "Web";
    svc->status = ServiceStatus::Down;
    s.set_services({svc});
    std::vector<IncidentSnapshot> inc{
        {7, "web", "down", "<script>alert(\"x\")</script>", "2026-11-29T00:00:00Z", "", {}}};
    auto html = StatusRenderer{}.render_html(s, 0, inc, "csrf-token");
    // The dashboard's own SSE <script> is expected; the injected payload is not.
    CHECK(html.find("<script>alert") == std::string::npos);
    CHECK(html.find("&lt;script&gt;") != std::string::npos);
    CHECK(html.find("name=\"csrf\" value=\"csrf-token\"") != std::string::npos);
    CHECK(html.find("name=\"service_id\" value=\"web\"") != std::string::npos);
    CHECK(html.find("name=\"id\" value=\"7\"") != std::string::npos);
}

TEST_CASE("renderer escapes quotes in incident form attributes")
{
    Storage s;
    auto svc    = std::make_shared<Service>();
    svc->id     = "a\"b'c";
    svc->name   = "Quoted";
    svc->status = ServiceStatus::Up;
    s.set_services({svc});

    std::vector<IncidentSnapshot> const inc{
        {9, svc->id, "maintenance", "quoted <desc>", "2026-11-29T00:00:00Z", "", {}}};
    std::string const token = "t\"o'k<en&";
    auto const html         = StatusRenderer{}.render_html(s, 0, inc, token);

    // Read up to the first raw quote after the marker: a quote breakout would
    // truncate the value instead of producing the fully escaped attribute.
    auto attribute_value = [&html](std::string_view marker) {
        auto const start = html.find(marker);
        REQUIRE(start != std::string::npos);
        auto const value_start = start + marker.size();
        auto const end         = html.find('"', value_start);
        REQUIRE(end != std::string::npos);
        return html.substr(value_start, end - value_start);
    };
    CHECK((attribute_value("name=\"service_id\" value=\"")) == ("a&quot;b&#39;c"));
    CHECK((attribute_value("name=\"csrf\" value=\"")) == ("t&quot;o&#39;k&lt;en&amp;"));

    std::string const escaped_csrf = "name=\"csrf\" value=\"t&quot;o&#39;k&lt;en&amp;\"";
    auto const first_csrf          = html.find(escaped_csrf);
    REQUIRE(first_csrf != std::string::npos);
    // Both incident forms and the logout control must carry the escaped token.
    CHECK(html.find(escaped_csrf, first_csrf + escaped_csrf.size()) != std::string::npos);
    CHECK(html.find("action=\"/incident/close?id=9\"") != std::string::npos);
    CHECK(html.find("value=\"a\"b'c\"") == std::string::npos);
    CHECK(html.find("value=\"t\"o'k<en&\"") == std::string::npos);
}

TEST_CASE("public dashboard has no incident or admin controls")
{
    Storage s;
    auto plain = StatusRenderer{}.render_html(s);
    CHECK(plain.find("name=\"csrf\"") == std::string::npos);
    CHECK(plain.find("Incident") != std::string::npos); // new column
    CHECK(plain.find("/admin/password") == std::string::npos);
    CHECK(plain.find("/logout") == std::string::npos);
    // No session, so no SSE subscription (the endpoint would reject it).
    CHECK(plain.find("EventSource") == std::string::npos);
}

TEST_CASE("status page is mobile-friendly")
{
    Storage s;
    auto const html = StatusRenderer{}.render_html(s);
    CHECK(html.find("name=\"viewport\" content=\"width=device-width") != std::string::npos);
    CHECK(html.find("@media (max-width: 640px)") != std::string::npos);
}

TEST_CASE("authenticated dashboard subscribes to live SSE updates")
{
    Storage s;
    auto html = StatusRenderer{}.render_html(s, 0, {}, "csrf-token");
    CHECK(html.find("new EventSource('/api/v1/events')") != std::string::npos);
    CHECK(html.find("'status.updated'") != std::string::npos);
    CHECK(html.find("'incident.closed'") != std::string::npos);
    CHECK(html.find("'config.updated'") != std::string::npos);
}

TEST_CASE("authenticated dashboard exposes password and logout controls")
{
    Storage s;
    std::string const token = "t\"o'k<en&";
    auto html               = StatusRenderer{}.render_html(s, 0, {}, token);
    CHECK(html.find("<a href=\"/admin/password\">Change password</a>") != std::string::npos);
    CHECK(html.find("action=\"/logout\"") != std::string::npos);
    CHECK(html.find("name=\"csrf\" value=\"t&quot;o&#39;k&lt;en&amp;\"") != std::string::npos);
    CHECK(html.find("value=\"t\"o'k<en&\"") == std::string::npos);
}

TEST_CASE("renderer inserts refresh meta tag only when requested")
{
    Storage s;
    auto plain = StatusRenderer{}.render_html(s);
    CHECK(plain.find("http-equiv=\"refresh\"") == std::string::npos);

    auto dynamic          = StatusRenderer{}.render_html(s, 30);
    auto const head_open  = dynamic.find("<head>");
    auto const head_close = dynamic.find("</head>");
    auto const meta       = dynamic.find("<meta http-equiv=\"refresh\" content=\"30\">");
    REQUIRE(head_open != std::string::npos);
    REQUIRE(head_close != std::string::npos);
    REQUIRE(meta != std::string::npos);
    CHECK(meta > head_open);
    CHECK(meta < head_close);

    auto zero = StatusRenderer{}.render_html(s, 0);
    CHECK(zero.find("http-equiv=\"refresh\"") == std::string::npos);

    // generated_at is a whole-second timestamp computed independently per
    // render, so drop that line before comparing the rest of the two bodies.
    auto without_timestamp = [](std::string html) {
        auto const start = html.find("<p class=\"meta\">Generated at ");
        if (start != std::string::npos) {
            auto const end = html.find('\n', start);
            if (end != std::string::npos) {
                html.erase(start, end - start + 1);
            }
        }
        return html;
    };
    CHECK(without_timestamp(zero) == without_timestamp(plain));
}

TEST_CASE("renderer handles an empty service list")
{
    Storage s;
    auto json = StatusRenderer{}.render_json(s);
    CHECK(json.find("\"services\": []") != std::string::npos);
    CHECK(json.find("\"status\": \"up\"") != std::string::npos);
    CHECK_FALSE(StatusRenderer{}.render_html(s).empty());

    auto parsed   = simdjson::ondemand::parser{};
    auto doc      = parsed.iterate(json);
    auto services = doc["services"].get_array();
    CHECK((services.count_elements().value()) == (0));
    CHECK((std::string_view(doc["status"].get_string().value())) == ("up"));
}

TEST_CASE("renderer computes aggregate status")
{
    Storage s;
    auto a    = std::make_shared<Service>();
    a->status = ServiceStatus::Up;
    auto b    = std::make_shared<Service>();
    b->status = ServiceStatus::Down;
    s.set_services({a, b});
    CHECK(StatusRenderer{}.render_json(s).find("\"status\": \"down\"") != std::string::npos);

    s.set_services({a});
    CHECK(StatusRenderer{}.render_json(s).find("\"status\": \"up\"") != std::string::npos);

    auto unknown = std::make_shared<Service>();
    s.set_services({a, unknown});
    CHECK(StatusRenderer{}.render_json(s).find("\"status\": \"degraded\"") != std::string::npos);
}

TEST_CASE("renderer treats maintenance services as degraded in aggregate status")
{
    Storage s;
    auto maintained               = std::make_shared<Service>();
    maintained->status            = ServiceStatus::Up;
    maintained->is_in_maintenance = true;
    s.set_services({maintained});
    CHECK(StatusRenderer{}.render_json(s).find("\"status\": \"degraded\"") != std::string::npos);

    auto down    = std::make_shared<Service>();
    down->status = ServiceStatus::Down;
    s.set_services({maintained, down});
    CHECK(StatusRenderer{}.render_json(s).find("\"status\": \"down\"") != std::string::npos);
}

TEST_CASE("renderer marks inline style and script for the CSP nonce")
{
    Storage s;
    auto svc    = std::make_shared<Service>();
    svc->id     = "web";
    svc->name   = "Web";
    svc->status = ServiceStatus::Up;
    s.set_services({svc});
    auto const html        = StatusRenderer{}.render_html(s, 0, {}, "csrf-token");
    auto const placeholder = std::string(kCspNoncePlaceholder);
    CHECK(html.find("<style nonce=\"" + placeholder + "\">") != std::string::npos);
    CHECK(html.find("<script nonce=\"" + placeholder + "\">") != std::string::npos);
}

TEST_CASE("write_reports writes both files")
{
    Storage s;
    Config cfg;
    cfg.status_json_path = unique_temp_path(".json").string();
    cfg.status_html_path = unique_temp_path(".html").string();
    StatusRenderer{}.write_reports(s, cfg);
    CHECK(std::filesystem::exists(cfg.status_json_path));
    CHECK(std::filesystem::exists(cfg.status_html_path));

    // The file report is not served with a CSP header, so no nonce is written.
    std::string html;
    {
        std::ifstream html_file(cfg.status_html_path);
        html.assign(std::istreambuf_iterator<char>(html_file), std::istreambuf_iterator<char>());
    }
    CHECK(html.find(std::string(kCspNoncePlaceholder)) == std::string::npos);
    CHECK(html.find("nonce=") == std::string::npos);

    std::error_code ec;
    CHECK(std::filesystem::remove(cfg.status_json_path, ec));
    CHECK(std::filesystem::remove(cfg.status_html_path, ec));
}

TEST_CASE("relative report paths resolve against data_dir")
{
    Storage s;
    auto const dir = unique_temp_path("dir");
    Config cfg;
    cfg.data_dir         = dir.string();
    cfg.status_json_path = "status.json";
    cfg.status_html_path = "sub/status.html";
    StatusRenderer{}.write_reports(s, cfg);
    CHECK(std::filesystem::exists(dir / "status.json"));
    CHECK(std::filesystem::exists(dir / "sub" / "status.html"));

    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
}

TEST_CASE("renderer exposes flapping alongside the real status")
{
    Storage s;
    auto svc                   = std::make_shared<Service>();
    svc->id                    = "api";
    svc->name                  = "API";
    svc->status                = ServiceStatus::Down;
    svc->is_flapping           = true;
    svc->flap_transition_count = 4;
    auto stamp                 = [](std::string_view text) {
        std::array<char, 20> chars{};
        std::copy_n(text.data(), chars.size(), chars.begin());
        return LastChecked{chars};
    };
    svc->flap_started_at = stamp("2026-12-01T10:00:00Z");
    s.set_services({svc});

    auto const json = StatusRenderer{}.render_json(s);
    auto parser     = simdjson::ondemand::parser{};
    auto padded     = simdjson::padded_string(json);
    auto doc        = parser.iterate(padded);
    auto service    = doc["services"].at(std::size_t{0});
    CHECK(service["is_flapping"].get_bool().value());
    CHECK((std::string_view(service["status"].get_string().value())) == ("down"));
    CHECK((std::string_view(service["flap_started_at"].get_string().value())) == ("2026-12-01T10:00:00Z"));
    CHECK((service["flap_transition_count"].get_int64().value()) == (4));
    CHECK((std::string_view(doc["status"].get_string().value())) == ("down"));

    auto const html = StatusRenderer{}.render_html(s);
    CHECK(html.find("class=\"flapping\"") != std::string::npos);
    CHECK(html.find("4 transitions") != std::string::npos);
    CHECK(html.find("2026-12-01T10:00:00Z") != std::string::npos);
}

TEST_CASE("renderer emits null flap start when not flapping")
{
    Storage s;
    auto svc    = std::make_shared<Service>();
    svc->status = ServiceStatus::Up;
    s.set_services({svc});
    auto const json = StatusRenderer{}.render_json(s);
    CHECK(json.find("\"is_flapping\": false") != std::string::npos);
    CHECK(json.find("\"flap_started_at\": null") != std::string::npos);
    CHECK(json.find("\"flap_transition_count\": 0") != std::string::npos);
}

TEST_CASE("renderer treats flapping as degraded in aggregate status")
{
    Storage s;
    auto svc         = std::make_shared<Service>();
    svc->status      = ServiceStatus::Up;
    svc->is_flapping = true;
    s.set_services({svc});
    CHECK(StatusRenderer{}.render_json(s).find("\"status\": \"degraded\"") != std::string::npos);
}
