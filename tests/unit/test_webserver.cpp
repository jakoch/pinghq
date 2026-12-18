// Copyright 2026 Jens A. Koch.
// SPDX-License-Identifier: MIT
// This file is part of jakoch/pinghq.

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_exception.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>

#include <simdjson.h>

#include "core/config/Config.h"
#include "core/db/SqliteDb.h"
#include "core/status/StatusRenderer.h"
#include "core/storage/Storage.h"
#include "core/web/WebServer.h"
#include "http_client.h"
#include "test_util.h"

namespace
{

    // A fresh root per test run. `path` is the configured static_dir; `outside.css`
    // is a sibling with an allowed extension, so traversal attempts have a real
    // target and cannot pass merely because `.css` is outside the MIME allowlist.
    struct TempAssetDir
    {
            std::filesystem::path root;
            std::filesystem::path path;    // configured static_dir
            std::filesystem::path outside; // sibling of static_dir, same allowed extension

            TempAssetDir()
            {
                static std::atomic<std::uint64_t> counter{0};
                auto const ticks = std::chrono::steady_clock::now().time_since_epoch().count();
                root = std::filesystem::temp_directory_path() /
                       ("pinghq_assets_test_" + std::to_string(ticks) + "_" + std::to_string(counter.fetch_add(1)));
                path = root / "assets";
                std::filesystem::create_directories(path);
                write("style.css", "body {}");
                write("a b.css", "space body");
                write("secret.txt", "secret");
                std::filesystem::create_directories(path / "sub");
                write("sub/nested.css", "nested");
                outside = root / "outside.css";
                write_file(outside, "outside body");
            }

            ~TempAssetDir()
            {
                std::error_code ec;
                std::filesystem::remove_all(root, ec);
            }

            void write(std::string const & name, std::string const & contents)
            {
                write_file(path / name, contents);
            }

            static void write_file(std::filesystem::path const & file, std::string const & contents)
            {
                std::ofstream out(file, std::ios::binary);
                if (!out) {
                    throw std::runtime_error("cannot create temp asset: " + file.string());
                }
                out << contents;
                if (!out) {
                    throw std::runtime_error("cannot write temp asset: " + file.string());
                }
            }
    };

} // namespace

TEST_CASE("webserver serves status and JSON routes")
{
    auto dir = unique_temp_dir();
    Storage s;
    auto svc        = std::make_shared<Service>();
    svc->id         = "web-a";
    svc->name       = "Web A";
    svc->status     = ServiceStatus::Up;
    svc->latency_ms = 1.5;
    s.set_services({svc});
    Config cfg;
    cfg.web.enabled         = true;
    cfg.web.bind            = "127.0.0.1";
    cfg.web.port            = 0;
    cfg.web.refresh_seconds = 30;
    cfg.data_dir            = dir.string();

    WebServer server(s);
    CHECK((server.port()) == (0));
    server.start(cfg);
    auto port = server.port();
    REQUIRE(port > 0);

    for (char const * path : {"/", "/status", "/status.html"}) {
        auto r = http_get(port, path);
        CHECK((r.status) == (200));
        CHECK((r.content_type) == ("text/html; charset=utf-8"));
        CHECK((r.header("X-Content-Type-Options")) == ("nosniff"));
        CHECK(r.body.find("Web A") != std::string::npos);
        CHECK(r.body.find("<meta http-equiv=\"refresh\" content=\"30\">") != std::string::npos);
        // The public dashboard must not leak admin-only incident forms.
        CHECK(r.body.find("/incident/create") == std::string::npos);
        CHECK(r.body.find("name=\"csrf\"") == std::string::npos);
        CHECK(r.body.find("/admin/password") == std::string::npos);
        CHECK(r.body.find("/logout") == std::string::npos);
    }
    for (char const * path : {"/status.json", "/api/status"}) {
        auto r = http_get(port, path);
        CHECK((r.status) == (200));
        CHECK((r.content_type) == ("application/json; charset=utf-8"));
        auto parsed = simdjson::ondemand::parser{};
        auto doc    = parsed.iterate(r.body);
        CHECK((std::string_view(doc["services"].at(std::size_t{0})["id"].get_string().value())) == ("web-a"));
        CHECK((std::string_view(doc["status"].get_string().value())) == ("up"));
    }
    auto queried = http_get(port, "/api/status?x=1");
    CHECK((queried.status) == (200));
    CHECK((queried.content_type) == ("application/json; charset=utf-8"));
    CHECK(queried.body.find("web-a") != std::string::npos);
    server.stop();
}

TEST_CASE("security headers on every response")
{
    auto dir = unique_temp_dir();
    Storage s;
    Config cfg;
    cfg.web.enabled = true;
    cfg.web.bind    = "127.0.0.1";
    cfg.web.port    = 0;
    cfg.data_dir    = dir.string();
    WebServer server(s);
    server.start(cfg);
    auto port = server.port();

    for (auto const & r :
         {http_get(port, "/api/status"),
          http_get(port, "/nope"),
          http_request(port, "/status.json", "POST"),
          http_get(port, "/login")}) {
        CHECK((r.header("X-Content-Type-Options")) == ("nosniff"));
        CHECK((r.header("Referrer-Policy")) == ("no-referrer"));
        CHECK((r.header("Cross-Origin-Resource-Policy")) == ("same-origin"));
        CHECK((r.header("Cache-Control")) == ("no-store"));
        CHECK(r.header("Access-Control-Allow-Origin").empty());
    }
    // CSP is sent with HTML documents only; the nonce in the header is the one
    // that authorizes the page's inline style and script elements.
    CHECK(http_get(port, "/api/status").header("Content-Security-Policy").empty());
    auto const page = http_get(port, "/login");
    auto const csp  = page.header("Content-Security-Policy");
    CHECK(csp.find("default-src 'self'") != std::string::npos);
    CHECK(csp.find("frame-ancestors 'none'") != std::string::npos);
    auto const nonce_pos = csp.find("'nonce-");
    REQUIRE(nonce_pos != std::string::npos);
    auto const nonce_end = csp.find('\'', nonce_pos + 7);
    REQUIRE(nonce_end != std::string::npos);
    auto const nonce = csp.substr(nonce_pos + 7, nonce_end - nonce_pos - 7);
    CHECK(page.body.find("nonce=\"" + nonce + "\"") != std::string::npos);
    server.stop();
}

TEST_CASE("api v1 requests are rate limited per client address")
{
    auto dir = unique_temp_dir();
    Storage s;
    Config cfg;
    cfg.web.enabled = true;
    cfg.web.bind    = "127.0.0.1";
    cfg.web.port    = 0;
    cfg.data_dir    = dir.string();
    WebServer server(s);
    server.start(cfg);
    auto const port = server.port();
    REQUIRE(port > 0);

    // 600 requests per minute are allowed; the next one is rejected.
    for (int i = 0; i < 600; ++i) {
        REQUIRE((http_get(port, "/api/v1/status").status) == (200));
    }
    auto const limited = http_get(port, "/api/v1/status");
    CHECK((limited.status) == (429));
    CHECK((limited.header("Retry-After")) == ("60"));
    CHECK(limited.body.find("\"code\":\"rate_limited\"") != std::string::npos);
    // The legacy (non-v1) surface is not part of the API bucket.
    CHECK((http_get(port, "/status.json").status) == (200));
    server.stop();
}

TEST_CASE("cors never reflects Origin or allows star")
{
    auto dir = unique_temp_dir();
    Storage s;
    Config cfg;
    cfg.web.enabled        = true;
    cfg.web.bind           = "127.0.0.1";
    cfg.web.port           = 0;
    cfg.data_dir           = dir.string();
    cfg.web.allowed_origin = "https://admin.example.com";
    WebServer server(s);
    server.start(cfg);
    auto port = server.port();
    auto r    = http_request(port, "/api/status", "GET", "", "", "", "Origin: https://evil.example\r\n");
    CHECK((r.status) == (200));
    CHECK((r.header("Access-Control-Allow-Origin")) == ("https://admin.example.com"));
    CHECK((r.header("Access-Control-Allow-Origin")) != ("*"));
    server.stop();
}

TEST_CASE("webserver rejects non-GET methods and unknown paths")
{
    auto dir = unique_temp_dir();
    Storage s;
    Config cfg;
    cfg.web.enabled = true;
    cfg.web.bind    = "127.0.0.1";
    cfg.web.port    = 0;
    cfg.data_dir    = dir.string();
    WebServer server(s);
    server.start(cfg);
    auto put = http_request(server.port(), "/status.json", "PUT");
    CHECK((put.status) == (405));
    CHECK((put.allow_header) == ("GET, POST"));
    auto missing = http_get(server.port(), "/nope");
    CHECK((missing.status) == (404));
    CHECK((missing.content_type) == ("text/plain; charset=utf-8"));
    server.stop();
    server.stop(); // idempotent
}

TEST_CASE("webserver serves metrics")
{
    auto dir = unique_temp_dir();
    Storage s;
    auto svc    = std::make_shared<Service>();
    svc->id     = "m";
    svc->status = ServiceStatus::Up;
    s.set_services({svc});
    Config cfg;
    cfg.web.enabled = true;
    cfg.web.bind    = "127.0.0.1";
    cfg.web.port    = 0;
    cfg.data_dir    = dir.string();
    WebServer server(s);
    server.start(cfg);
    auto r = http_get(server.port(), "/metrics");
    CHECK((r.status) == (200));
    CHECK((r.content_type) == ("text/plain; version=0.0.4; charset=utf-8"));
    CHECK(r.body.find("pinghq_services_total 1\n") != std::string::npos);
    CHECK(r.body.find("pinghq_service_up{id=\"m\"} 1\n") != std::string::npos);

    auto queried = http_get(server.port(), "/metrics?x=1");
    CHECK((queried.status) == (200));
    CHECK((queried.content_type) == ("text/plain; version=0.0.4; charset=utf-8"));
    CHECK(queried.body.find("pinghq_services_total 1\n") != std::string::npos);
    server.stop();
}

TEST_CASE("static assets reject traversal and disallowed files")
{
    auto dir = unique_temp_dir();
    TempAssetDir temp;
    for (char const * name :
         {"script.js", "logo.png", "photo.jpg", "photo.jpeg", "anim.gif", "icon.svg", "fav.ico", "pic.webp"}) {
        temp.write(name, "asset");
    }

    Storage s;
    Config cfg;
    cfg.web.enabled    = true;
    cfg.web.bind       = "127.0.0.1";
    cfg.web.port       = 0;
    cfg.data_dir       = dir.string();
    cfg.web.static_dir = temp.path.string();
    WebServer server(s);
    server.start(cfg);
    auto ok = http_get(server.port(), "/assets/style.css");
    CHECK((ok.status) == (200));
    CHECK((ok.content_type) == ("text/css; charset=utf-8"));
    CHECK((ok.body) == ("body {}"));

    // Percent decoding must be observable: without it this filename does not
    // exist.
    auto decoded = http_get(server.port(), "/assets/a%20b.css");
    CHECK((decoded.status) == (200));
    CHECK((decoded.content_type) == ("text/css; charset=utf-8"));
    CHECK((decoded.body) == ("space body"));

    auto queried = http_get(server.port(), "/assets/style.css?v=1");
    CHECK((queried.status) == (200));
    CHECK((queried.content_type) == ("text/css; charset=utf-8"));
    CHECK((queried.body) == ("body {}"));

    struct MimeCase
    {
            char const * path;
            char const * content_type;
    };
    for (auto const & c : std::array<MimeCase, 8>{
             {{"/assets/script.js", "application/javascript; charset=utf-8"},
              {"/assets/logo.png", "image/png"},
              {"/assets/photo.jpg", "image/jpeg"},
              {"/assets/photo.jpeg", "image/jpeg"},
              {"/assets/anim.gif", "image/gif"},
              {"/assets/icon.svg", "image/svg+xml"},
              {"/assets/fav.ico", "image/x-icon"},
              {"/assets/pic.webp", "image/webp"}}}) {
        auto r = http_get(server.port(), c.path);
        CHECK((r.status) == (200));
        CHECK(r.content_type == c.content_type);
    }

    // Traversal attempts target a real decoy with an allowed extension next to
    // static_dir. Together with the positive decoding check above, a decode or
    // traversal regression is observable rather than masked by the MIME filter.
    for (char const * path :
         {"/assets/../outside.css",
          "/assets/%2e%2e/outside.css",
          "/assets/%2e%2e%2foutside.css",
          "/assets/..%2foutside.css",
          "/assets/C:/outside.css",
          "/assets/%5coutside.css",
          "/assets/%2e%2e%5coutside.css"}) {
        CHECK((http_get(server.port(), path).status) == (404));
    }
    // These canonicalize back inside static_dir, so containment alone would
    // allow them: only the explicit ".." and leading-'/' guards can reject.
    CHECK((http_get(server.port(), "/assets/sub/../style.css").status) == (404));
    CHECK((http_get(server.port(), "/assets/" + (temp.path / "style.css").string()).status) == (404));
    // Absolute form: without the leading-'/' guard, root / absolute path
    // resolves to the sibling decoy itself.
    CHECK((http_get(server.port(), "/assets/" + temp.outside.string()).status) == (404));
    // Disallowed extension, with and without encoding.
    CHECK((http_get(server.port(), "/assets/secret.txt").status) == (404));
    CHECK((http_get(server.port(), "/assets/%2e%2e/secret.txt").status) == (404));
    CHECK((http_get(server.port(), "/assets//etc/passwd").status) == (404));

#ifndef _WIN32
    // A symlink inside static_dir must not expose a file outside it.
    std::error_code link_ec;
    std::filesystem::create_symlink("/etc/passwd", temp.path / "escape.css", link_ec);
    REQUIRE_FALSE(link_ec);
    CHECK((http_get(server.port(), "/assets/escape.css").status) == (404));
#endif

    server.stop();
}

TEST_CASE("static assets deny VCS metadata and dotfiles")
{
    auto dir = unique_temp_dir();
    TempAssetDir temp;
    std::filesystem::create_directories(temp.path / ".git");
    std::filesystem::create_directories(temp.path / ".svn");
    std::filesystem::create_directories(temp.path / ".hg");
    std::filesystem::create_directories(temp.path / "sub" / ".git");
    temp.write(".git/config", "git config");
    temp.write(".env", "SECRET=1");
    // The leaf files below use allow-listed extensions on purpose: without a
    // component-level denial they are reachable regular files and would be
    // served, so the MIME filter cannot mask a regression of this check.
    temp.write(".git/config.css", "git secret");
    temp.write(".svn/entries.css", "svn secret");
    temp.write(".hg/store.css", "hg secret");
    temp.write(".env.css", "env secret");
    temp.write(".hidden.css", "hidden secret");
    temp.write("sub/.git/config.css", "nested git secret");

    Storage s;
    Config cfg;
    cfg.web.enabled    = true;
    cfg.web.bind       = "127.0.0.1";
    cfg.web.port       = 0;
    cfg.data_dir       = dir.string();
    cfg.web.static_dir = temp.path.string();
    WebServer server(s);
    server.start(cfg);
    auto port = server.port();

    CHECK((http_get(port, "/assets/style.css").status) == (200));
    CHECK((http_get(port, "/assets/sub/nested.css").status) == (200));

    for (char const * path :
         {"/assets/.git/config",
          "/assets/.git/config.css",
          "/assets/%2egit/config.css",
          "/assets/.svn/entries.css",
          "/assets/.hg/store.css",
          "/assets/.env",
          "/assets/.env.css",
          "/assets/%2eenv.css",
          "/assets/.hidden.css",
          "/assets/sub/./.git/config.css",
          "/assets/sub/.git/config.css"}) {
        CHECK((http_get(port, path).status) == (404));
    }
    server.stop();
}

TEST_CASE("static assets require a configured directory")
{
    auto dir = unique_temp_dir();
    Storage s;
    Config cfg;
    cfg.web.enabled = true;
    cfg.web.bind    = "127.0.0.1";
    cfg.web.port    = 0;
    cfg.data_dir    = dir.string();
    REQUIRE(cfg.web.static_dir.empty());
    WebServer server(s);
    server.start(cfg);
    auto r = http_get(server.port(), "/assets/style.css");
    CHECK((r.status) == (404));
    CHECK((r.content_type) == ("text/plain; charset=utf-8"));
    server.stop();
}

TEST_CASE("webserver reports a failed bind and leaves the port unpublished")
{
    auto dir = unique_temp_dir();
    Storage s;
    Config cfg;
    cfg.web.enabled = true;
    cfg.web.bind    = "127.0.0.1";
    cfg.web.port    = 0;
    cfg.data_dir    = dir.string();

    WebServer first(s);
    first.start(cfg);
    auto const port = first.port();
    REQUIRE(port > 0);

    Config busy   = cfg;
    busy.web.port = static_cast<int>(port);
    WebServer second(s);
    CHECK((second.port()) == (0));
    std::string const expected = "127.0.0.1:" + std::to_string(port);
    CHECK_THROWS_MATCHES(
        second.start(busy),
        std::runtime_error,
        Catch::Matchers::MessageMatches(Catch::Matchers::ContainsSubstring(expected.c_str())));
    CHECK((second.port()) == (0));

    first.stop();
    CHECK((first.port()) == (0));
}

TEST_CASE("webserver restarts after stop")
{
    auto dir = unique_temp_dir();
    Storage s;
    Config cfg;
    cfg.web.enabled = true;
    cfg.web.bind    = "127.0.0.1";
    cfg.web.port    = 0;
    cfg.data_dir    = dir.string();

    WebServer server(s);
    server.start(cfg);
    auto const first_port = server.port();
    REQUIRE(first_port > 0);
    CHECK((http_get(first_port, "/status.json").status) == (200));

    server.stop();
    CHECK((server.port()) == (0));

    server.start(cfg);
    auto const second_port = server.port();
    REQUIRE(second_port > 0);
    CHECK((http_get(second_port, "/status.json").status) == (200));

    server.stop();
    CHECK((server.port()) == (0));
}

TEST_CASE("webserver brackets unbracketed IPv6 bind literals")
{
    auto dir = unique_temp_dir();
    Storage s;
    Config cfg;
    cfg.web.enabled = true;
    cfg.web.bind    = "::1";
    cfg.web.port    = 0;
    cfg.data_dir    = dir.string();
    WebServer server(s);

    // The literal must never reach mongoose as `http://::1:port`, which silently
    // becomes a wildcard bind. On builds with IPv6 disabled the bracketed form
    // fails closed; the error must still show that the host was bracketed.
    try {
        server.start(cfg);
    } catch (std::runtime_error const & error) {
        CHECK(std::string(error.what()).find("[::1]") != std::string::npos);
        CHECK((server.port()) == (0));
        return;
    }

    auto const port = server.port();
    REQUIRE(port > 0);
    Config busy   = cfg;
    busy.web.port = static_cast<int>(port);
    WebServer second(s);
    std::string const expected = "[::1]:" + std::to_string(port);
    CHECK_THROWS_MATCHES(
        second.start(busy),
        std::runtime_error,
        Catch::Matchers::MessageMatches(Catch::Matchers::ContainsSubstring(expected.c_str())));
    CHECK((second.port()) == (0));
    server.stop();
}

TEST_CASE("login logout and password change")
{
    auto dir = unique_temp_dir();
    Storage s;
    Config cfg;
    cfg.web.enabled = true;
    cfg.web.bind    = "127.0.0.1";
    cfg.web.port    = 0;
    cfg.data_dir    = dir.string();
    WebServer server(s);
    server.start(cfg);
    auto port = server.port();

    auto form = http_get(port, "/login");
    CHECK((form.status) == (200));
    auto nonce_cookie = form.header("Set-Cookie"); // contains pinghq_login_nonce=...
    auto nonce        = extract_hidden(form.body, "csrf");
    auto pw           = read_text(dir / "initial_admin_password");
    auto login = http_post(port, "/login", "username=admin&password=" + urlencode(pw) + "&csrf=" + nonce, nonce_cookie);
    CHECK((login.status) == (303));
    // A forced first change must land on the change form, not the anonymous page.
    CHECK((login.header("Location")) == ("/admin/password"));
    auto session_cookie = cookie_from_set_cookie(login.header("Set-Cookie"));
    CHECK(session_cookie.find("HttpOnly") != std::string::npos);
    CHECK(session_cookie.find("SameSite=Strict") != std::string::npos);

    auto forced = http_get(port, "/incident/list", session_cookie);
    CHECK((forced.status) == (403)); // must change password first
    auto password_form = http_get(port, "/admin/password", session_cookie);
    REQUIRE(password_form.status == 200);
    auto csrf = extract_hidden(password_form.body, "csrf");
    REQUIRE_FALSE(csrf.empty());
    CHECK(
        (http_post(
             port,
             "/admin/password",
             "current_password=" + urlencode(pw) + "&new_password=a-very-long-new-password",
             session_cookie)
             .status) == (403));
    CHECK(
        (http_post(
             port,
             "/admin/password",
             "current_password=" + urlencode(pw) + "&new_password=a-very-long-new-password&csrf=wrong",
             session_cookie)
             .status) == (403));
    auto change = http_post(
        port,
        "/admin/password",
        "current_password=" + urlencode(pw) + "&new_password=a-very-long-new-password&csrf=" + csrf,
        session_cookie);
    CHECK((change.status) == (303));
    CHECK(change.header("Location").find("/login") != std::string::npos);
    CHECK_FALSE(http_get(port, "/incident/list", session_cookie).status == 200);

    auto form2            = http_get(port, "/login");
    auto new_nonce_cookie = form2.header("Set-Cookie");
    auto new_nonce        = extract_hidden(form2.body, "csrf");
    auto login2           = http_post(
        port, "/login", "username=admin&password=a-very-long-new-password&csrf=" + new_nonce, new_nonce_cookie);
    CHECK((login2.status) == (303));
    CHECK((login2.header("Location")) == ("/")); // no forced change after rotation
    auto cookie2    = cookie_from_set_cookie(login2.header("Set-Cookie"));
    auto dashboard2 = http_get(port, "/", cookie2);
    CHECK((dashboard2.status) == (200));
    CHECK(dashboard2.body.find("href=\"/admin/password\"") != std::string::npos);
    CHECK(dashboard2.body.find("action=\"/logout\"") != std::string::npos);
    auto page2 = http_get(port, "/admin/password", cookie2);
    REQUIRE(page2.status == 200);
    auto csrf2 = extract_hidden(page2.body, "csrf");
    REQUIRE_FALSE(csrf2.empty());
    CHECK((http_post(port, "/logout", "csrf=x").status) == (401));    // no session
    CHECK((http_post(port, "/logout", "", cookie2).status) == (403)); // no CSRF
    CHECK((http_post(port, "/logout", "csrf=wrong", cookie2).status) == (403));
    auto out = http_post(port, "/logout", "csrf=" + csrf2, cookie2);
    CHECK((out.status) == (303));
    CHECK((http_get(port, "/admin/password", cookie2).status) == (303)); // session deleted
}

TEST_CASE("webserver request errors do not terminate the server thread")
{
    auto dir = unique_temp_dir();
    Storage s;
    Config cfg;
    cfg.web.enabled = true;
    cfg.web.bind    = "127.0.0.1";
    cfg.web.port    = 0;
    cfg.data_dir    = dir.string();
    auto server     = std::make_unique<WebServer>(s);
    server->start(cfg);
    auto const port   = server->port();
    auto const cookie = login_as_admin(port, dir); // fully provisioned session

    // Simulate a backend failure while the server is running: a second
    // connection drops the table that the authenticated route queries.
    {
        SqliteDb other(dir / "pinghq.db");
        REQUIRE(other.open());
        other.exec("DROP TABLE sessions");
    }
    std::ostringstream captured;
    auto* const previous_cerr = std::cerr.rdbuf(captured.rdbuf());
    auto const failed         = http_get(port, "/incident/list", cookie);
    std::cerr.rdbuf(previous_cerr);
    CHECK((failed.status) == (500));
    CHECK(failed.body.find("Internal server error") != std::string::npos);
    CHECK((failed.content_type) == ("text/plain; charset=utf-8"));
    // The detail goes to the operator log, never to the response.
    CHECK(captured.str().find("request failed") != std::string::npos);
    CHECK(failed.body.find("sessions") == std::string::npos);

    // The poll thread survived: unrelated routes keep serving normally.
    auto status = http_get(port, "/api/status");
    CHECK((status.status) == (200));
    CHECK(status.body.find("\"status\"") != std::string::npos);

    server->stop();
    // Windows cannot delete a file while the server still holds the database.
    server.reset();
    std::error_code ec;
    CHECK(std::filesystem::remove(dir / "pinghq.db", ec));
}

TEST_CASE("login enforces csrf, form limits and rate limits")
{
    auto dir = unique_temp_dir();
    Storage s;
    Config cfg;
    cfg.web.enabled = true;
    cfg.web.bind    = "127.0.0.1";
    cfg.web.port    = 0;
    cfg.data_dir    = dir.string();
    WebServer server(s);
    server.start(cfg);
    auto const port = server.port();

    auto form = http_get(port, "/login");
    REQUIRE(form.status == 200);
    CHECK((form.header("X-Content-Type-Options")) == ("nosniff"));
    auto const nonce_cookie = form.header("Set-Cookie");
    CHECK(nonce_cookie.find("pinghq_login_nonce=") != std::string::npos);
    auto const nonce = extract_hidden(form.body, "csrf");
    REQUIRE_FALSE(nonce.empty());

    CHECK((http_post(port, "/login", "username=admin&password=x&csrf=wrong", nonce_cookie).status) == (403));
    CHECK((http_post(port, "/login", "username=%ZZ&password=x&csrf=" + nonce, nonce_cookie).status) == (400));
    CHECK((http_post(port, "/login", std::string(9000, 'a'), nonce_cookie).status) == (413));
    CHECK((http_get(port, "/admin/password").status) == (303));
    CHECK((http_get(port, "/admin/password").header("Location")) == ("/login"));
    CHECK((http_post(port, "/admin/password", "").status) == (401));

    auto const password = read_text(dir / "initial_admin_password");
    CHECK_FALSE(password.empty());
    std::string const bad = "username=admin&password=wrong&csrf=" + nonce;
    for (int i = 0; i < 5; ++i) {
        CHECK((http_post(port, "/login", bad, nonce_cookie).status) == (401));
    }
    CHECK((http_post(port, "/login", bad, nonce_cookie).status) == (403)); // 5 failures / 60 s
}

TEST_CASE("authentication events are written to the security log")
{
    auto dir = unique_temp_dir();
    Storage s;
    Config cfg;
    cfg.web.enabled = true;
    cfg.web.bind    = "127.0.0.1";
    cfg.web.port    = 0;
    cfg.data_dir    = dir.string();
    WebServer server(s);
    server.start(cfg);
    auto const port = server.port();

    auto form               = http_get(port, "/login");
    auto const nonce_cookie = form.header("Set-Cookie");
    auto const nonce        = extract_hidden(form.body, "csrf");

    // RAII: a failing REQUIRE must not leave std::cerr redirected.
    struct CerrCapture
    {
            std::ostringstream stream;
            std::streambuf* previous = nullptr;
            CerrCapture() : previous(std::cerr.rdbuf(stream.rdbuf()))
            {
            }
            ~CerrCapture()
            {
                std::cerr.rdbuf(previous);
            }
    };

    std::string log_text;
    {
        CerrCapture capture;
        REQUIRE_FALSE(nonce.empty());

        CHECK((http_post(port, "/login", "username=admin&password=wrong&csrf=" + nonce, nonce_cookie).status) == (401));
        auto const password = read_text(dir / "initial_admin_password");
        auto const login    = http_post(
            port, "/login", "username=admin&password=" + urlencode(password) + "&csrf=" + nonce, nonce_cookie);
        CHECK((login.status) == (303));

        auto const cookie = cookie_from_set_cookie(login.header("Set-Cookie"));
        auto const page   = http_get(port, "/admin/password", cookie);
        REQUIRE(page.status == 200);
        auto const csrf = extract_hidden(page.body, "csrf");
        REQUIRE_FALSE(csrf.empty());
        auto const changed = http_post(
            port,
            "/admin/password",
            "current_password=" + urlencode(password) + "&new_password=" + urlencode("correct-horse-battery-staple") +
                "&csrf=" + csrf,
            cookie);
        CHECK((changed.status) == (303));
        log_text = capture.stream.str();
    }

    CHECK(log_text.find("event=login outcome=failure actor=admin") != std::string::npos);
    CHECK(log_text.find("event=login outcome=success actor=admin") != std::string::npos);
    CHECK(log_text.find("event=password_change outcome=success actor=admin") != std::string::npos);

    server.stop();
}

TEST_CASE("password change rejects bad csrf and weak passwords")
{
    auto dir = unique_temp_dir();
    Storage s;
    Config cfg;
    cfg.web.enabled = true;
    cfg.web.bind    = "127.0.0.1";
    cfg.web.port    = 0;
    cfg.data_dir    = dir.string();
    WebServer server(s);
    server.start(cfg);
    auto const port = server.port();

    auto form               = http_get(port, "/login");
    auto const nonce_cookie = form.header("Set-Cookie");
    auto const nonce        = extract_hidden(form.body, "csrf");
    auto const password     = read_text(dir / "initial_admin_password");
    auto login =
        http_post(port, "/login", "username=admin&password=" + urlencode(password) + "&csrf=" + nonce, nonce_cookie);
    REQUIRE(login.status == 303);
    auto const cookie = cookie_from_set_cookie(login.header("Set-Cookie"));
    CHECK((http_get(port, "/login", cookie).status) == (303)); // already authenticated

    auto page = http_get(port, "/admin/password", cookie);
    REQUIRE(page.status == 200);
    CHECK((page.header("X-Content-Type-Options")) == ("nosniff"));
    auto const csrf = extract_hidden(page.body, "csrf");
    REQUIRE_FALSE(csrf.empty());

    CHECK(
        (http_post(
             port,
             "/admin/password",
             "current_password=" + urlencode(password) + "&new_password=short&csrf=" + csrf,
             cookie)
             .status) == (400));
    CHECK(
        (http_post(
             port,
             "/admin/password",
             "current_password=" + urlencode(password) + "&new_password=a-very-long-new-password&csrf=wrong",
             cookie)
             .status) == (403));
    auto changed = http_post(
        port,
        "/admin/password",
        "current_password=" + urlencode(password) + "&new_password=a-very-long-new-password&csrf=" + csrf,
        cookie);
    CHECK((changed.status) == (303));
    CHECK(changed.header("Set-Cookie").find("Max-Age=0") != std::string::npos);
    CHECK_FALSE(std::filesystem::exists(dir / "initial_admin_password"));
}

TEST_CASE("login_as_admin helper produces a session with usable csrf")
{
    auto dir = unique_temp_dir();
    Storage s;
    Config cfg;
    cfg.web.enabled = true;
    cfg.web.bind    = "127.0.0.1";
    cfg.web.port    = 0;
    cfg.data_dir    = dir.string();
    WebServer server(s);
    server.start(cfg);
    auto const port = server.port();

    auto const cookie = login_as_admin(port, dir);
    CHECK(cookie.find("pinghq_session=") != std::string::npos);
    auto const csrf = csrf_of(cookie);
    REQUIRE_FALSE(csrf.empty());
    auto page = http_get(port, "/admin/password", cookie);
    REQUIRE(page.status == 200);
    CHECK(extract_hidden(page.body, "csrf") == csrf);
    auto changed = http_post(
        port,
        "/admin/password",
        "current_password=a-very-long-new-password&"
        "new_password=another-very-long-password&csrf=" +
            csrf,
        cookie);
    CHECK((changed.status) == (303));
}

TEST_CASE("secure cookies use host prefix and Secure attribute")
{
    auto dir = unique_temp_dir();
    Storage s;
    Config cfg;
    cfg.web.enabled        = true;
    cfg.web.bind           = "127.0.0.1";
    cfg.web.port           = 0;
    cfg.data_dir           = dir.string();
    cfg.web.secure_cookies = true;
    WebServer server(s);
    server.start(cfg);
    auto const port = server.port();

    auto form = http_get(port, "/login");
    REQUIRE(form.status == 200);
    auto const password = read_text(dir / "initial_admin_password");
    auto login          = http_post(
        port,
        "/login",
        "username=admin&password=" + urlencode(password) + "&csrf=" + extract_hidden(form.body, "csrf"),
        form.header("Set-Cookie"));
    REQUIRE(login.status == 303);
    auto const cookie_header = login.header("Set-Cookie");
    CHECK(cookie_header.find("__Host-pinghq_session=") != std::string::npos);
    CHECK(cookie_header.find("Secure") != std::string::npos);
    CHECK(cookie_header.find("HttpOnly") != std::string::npos);
    CHECK(cookie_header.find("SameSite=Strict") != std::string::npos);
    CHECK(cookie_header.find("Path=/") != std::string::npos);
    CHECK(cookie_header.find("Max-Age=1800") != std::string::npos);
}

TEST_CASE("reverify requires csrf and the current password")
{
    auto dir = unique_temp_dir();
    Storage s;
    Config cfg;
    cfg.web.enabled = true;
    cfg.web.bind    = "127.0.0.1";
    cfg.web.port    = 0;
    cfg.data_dir    = dir.string();
    WebServer server(s);
    server.start(cfg);
    auto const port   = server.port();
    auto const cookie = login_as_admin(port, dir);
    auto const csrf   = csrf_of(cookie);

    CHECK((http_post(port, "/admin/reverify", "password=x&next=/admin/config", cookie).status) == (403));
    CHECK((http_post(port, "/admin/reverify", "password=x&csrf=" + csrf, cookie).status) == (401));

    // A correct password verifies the session, but an external target is refused.
    auto const ok = http_post(
        port,
        "/admin/reverify",
        "password=" + urlencode("a-very-long-new-password") + "&csrf=" + csrf + "&next=//evil.example",
        cookie);
    CHECK((ok.status) == (303));
    CHECK((ok.header("Location")) == ("/admin/config"));

    // Five failed attempts per minute, then the bucket is limited.
    for (int i = 0; i < 4; ++i) {
        CHECK((http_post(port, "/admin/reverify", "password=x&csrf=" + csrf, cookie).status) == (401));
    }
    CHECK((http_post(port, "/admin/reverify", "password=x&csrf=" + csrf, cookie).status) == (403));
    server.stop();
}

TEST_CASE("admin mutations require step-up verification")
{
    auto dir = unique_temp_dir();
    Storage s;
    Config cfg;
    cfg.web.enabled = true;
    cfg.web.bind    = "127.0.0.1";
    cfg.web.port    = 0;
    cfg.data_dir    = dir.string();
    WebServer server(s);
    server.start(cfg);
    auto const port   = server.port();
    auto const cookie = login_as_admin(port, dir, false);
    auto const csrf   = csrf_of(cookie);

    std::string const history_form =
        "check_history_retention_days=90&max_check_results=1000&cleanup_interval_seconds=3600&csrf=" + csrf;
    std::string const role_form = "id=1&role=admin&csrf=" + csrf;

    // Without a recent re-verification the mutations are refused.
    auto const denied_config = http_post(port, "/admin/config/history", history_form, cookie);
    CHECK((denied_config.status) == (403));
    CHECK(denied_config.body.find("/admin/reverify") != std::string::npos);
    auto const denied_users = http_post(port, "/admin/users/role", role_form, cookie);
    CHECK((denied_users.status) == (403));
    CHECK(denied_users.body.find("/admin/reverify") != std::string::npos);

    auto const verified = http_post(
        port, "/admin/reverify", "password=" + urlencode("a-very-long-new-password") + "&csrf=" + csrf, cookie);
    REQUIRE((verified.status) == (303));

    // The same requests now go through.
    CHECK((http_post(port, "/admin/config/history", history_form, cookie).status) == (303));
    CHECK((http_post(port, "/admin/users/role", role_form, cookie).status) == (303));
    server.stop();
}

TEST_CASE("session revocation requires step-up and kills the other session")
{
    auto dir = unique_temp_dir();
    Storage s;
    Config cfg;
    cfg.web.enabled = true;
    cfg.web.bind    = "127.0.0.1";
    cfg.web.port    = 0;
    cfg.data_dir    = dir.string();
    WebServer server(s);
    server.start(cfg);
    auto const port    = server.port();
    auto const primary = login_as_admin(port, dir, false);

    // A second login for the same user creates another active session.
    auto const form         = http_get(port, "/login");
    auto const second_login = http_post(
        port,
        "/login",
        "username=admin&password=" + urlencode("a-very-long-new-password") +
            "&csrf=" + extract_hidden(form.body, "csrf"),
        form.header("Set-Cookie"));
    REQUIRE((second_login.status) == (303));
    auto const second = cookie_from_set_cookie(second_login.header("Set-Cookie"));

    auto const page = http_get(port, "/admin/password", primary);
    REQUIRE((page.status) == (200));
    CHECK(page.body.find("Active sessions") != std::string::npos);
    auto const csrf = extract_hidden(page.body, "csrf");

    // Without step-up the revocation is refused.
    CHECK((http_post(port, "/admin/sessions/revoke-others", "csrf=" + csrf, primary).status) == (403));
    // After re-verification it goes through and the other session is dead.
    auto const verified = http_post(
        port, "/admin/reverify", "password=" + urlencode("a-very-long-new-password") + "&csrf=" + csrf, primary);
    REQUIRE((verified.status) == (303));
    CHECK((http_post(port, "/admin/sessions/revoke-others", "csrf=" + csrf, primary).status) == (303));
    CHECK((http_get(port, "/admin/password", second).status) == (303)); // redirected to login
    CHECK((http_get(port, "/admin/password", primary).status) == (200));
    server.stop();
}
