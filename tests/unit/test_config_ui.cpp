// Copyright 2025-2026 Jens A. Koch.
// SPDX-License-Identifier: MIT
// This file is part of jakoch/pinghq.

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <utility>

#include "core/config/Config.h"
#include "core/web/WebServer.h"
#include "http_client.h"
#include "test_util.h"

namespace
{

    using FormParams = std::map<std::string, std::string>;

    Config make_test_config()
    {
        Config cfg;
        cfg.data_dir            = "./data";
        cfg.web.enabled         = true;
        cfg.web.bind            = "127.0.0.1";
        cfg.web.port            = 0; // auto-assign for tests
        cfg.web.static_dir      = "";
        cfg.web.refresh_seconds = 30;
        cfg.web.secure_cookies  = false;
        cfg.web.allowed_origin  = "";

        cfg.alerts.enabled         = true;
        cfg.alerts.webhook_url     = "https://hooks.example.com/alert";
        cfg.alerts.email.enabled   = true;
        cfg.alerts.email.starttls  = true;
        cfg.alerts.email.smtp_url  = "smtp://smtp.example.com:587";
        cfg.alerts.email.from      = "alerts@example.com";
        cfg.alerts.email.to        = "ops@example.com";
        cfg.alerts.email.username  = "alerts@example.com";
        cfg.alerts.email.password  = "original-secret";
        cfg.alerts.on_down         = true;
        cfg.alerts.on_recovery     = true;
        cfg.alerts.on_maintenance  = false;
        cfg.alerts.timeout_seconds = 10;
        cfg.alerts.max_retries     = 2;

        cfg.flap.enabled           = true;
        cfg.flap.window_seconds    = 900;
        cfg.flap.start_threshold   = 3;
        cfg.flap.stability_seconds = 600;

        cfg.history.check_history_retention_days = 90;
        cfg.history.max_check_results            = 100000;
        cfg.history.cleanup_interval_seconds     = 3600;

        cfg.incidents.incident_retention_days  = 90;
        cfg.incidents.max_closed_incidents     = 1000;
        cfg.incidents.cleanup_interval_seconds = 3600;

        cfg.worker_threads   = 2;
        cfg.default_interval = 60;
        cfg.status_json_path = "status.json";
        cfg.status_html_path = "status.html";
        cfg.max_cycles       = std::nullopt;

        auto service                  = std::make_shared<Service>();
        service->id                   = "web";
        service->name                 = "Web";
        service->type                 = CheckType::Http;
        service->target               = "https://example.com";
        service->method               = "GET";
        service->port                 = -1;
        service->interval             = 30;
        service->timeout              = 10;
        service->failure_threshold    = 2;
        service->maintenance          = false;
        service->is_in_maintenance    = false;
        service->incident_maintenance = false;
        cfg.services.push_back(std::move(service));

        return cfg;
    }

    struct TestServer
    {
            std::filesystem::path dir;
            Storage storage;
            Config cfg;
            WebServer server;

            TestServer() : dir(unique_temp_dir()), storage(), cfg(make_test_config()), server(storage)
            {
                cfg.data_dir = dir.string();
                server.start(cfg);
            }

            ~TestServer()
            {
                server.stop();
            }

            uint16_t port() const
            {
                return server.port();
            }

            std::string data_dir() const
            {
                return dir.string();
            }

            // Sensitive admin mutations require a recent re-verification.
            std::string verify_step_up(std::string const & cookie, std::string const & password)
            {
                auto const page       = http_get(port(), "/admin/password", cookie);
                auto const reverified = http_post(
                    port(),
                    "/admin/reverify",
                    "password=" + urlencode(password) + "&csrf=" + extract_hidden(page.body, "csrf"),
                    cookie);
                if (reverified.status != 303) {
                    throw std::runtime_error("step-up verification failed");
                }
                return cookie;
            }

            // Login as admin with a fresh password (no must_change_password)
            std::string login_as_admin()
            {
                // First, provision the admin (bootstrap)
                auto form = http_get(port(), "/login");
                if (form.status != 200) {
                    throw std::runtime_error("cannot load login form");
                }
                auto const nonce_cookie = form.header("Set-Cookie");
                auto const nonce        = extract_hidden(form.body, "csrf");

                // Read bootstrap password from our data dir
                std::string password = read_text(dir / "initial_admin_password");

                auto login = http_post(
                    port(),
                    "/login",
                    "username=admin&password=" + urlencode(password) + "&csrf=" + nonce,
                    nonce_cookie);
                if (login.status != 303) {
                    throw std::runtime_error("bootstrap login failed");
                }
                auto const session = cookie_from_set_cookie(login.header("Set-Cookie"));

                // Check if must_change_password is required
                auto change_form = http_get(port(), "/admin/password", session);
                if (change_form.status == 200) {
                    // Must change password - do it
                    auto new_pw  = "a-very-long-new-password";
                    auto changed = http_post(
                        port(),
                        "/admin/password",
                        "current_password=" + urlencode(password) + "&new_password=" + std::string(new_pw) +
                            "&csrf=" + extract_hidden(change_form.body, "csrf"),
                        session);
                    if (changed.status != 303) {
                        throw std::runtime_error("password change failed");
                    }

                    // Login with new password
                    auto form2  = http_get(port(), "/login");
                    auto login2 = http_post(
                        port(),
                        "/login",
                        "username=admin&password=" + std::string(new_pw) +
                            "&csrf=" + extract_hidden(form2.body, "csrf"),
                        form2.header("Set-Cookie"));
                    if (login2.status != 303) {
                        throw std::runtime_error("login with new password failed");
                    }
                    return verify_step_up(cookie_from_set_cookie(login2.header("Set-Cookie")), new_pw);
                }

                return verify_step_up(session, password);
            }

            // Login as admin with must_change_password=true (just bootstrap login)
            std::string login_as_admin_must_change()
            {
                auto form = http_get(port(), "/login");
                if (form.status != 200) {
                    throw std::runtime_error("cannot load login form");
                }
                auto const nonce_cookie = form.header("Set-Cookie");
                auto const nonce        = extract_hidden(form.body, "csrf");

                std::string password = read_text(dir / "initial_admin_password");

                auto login = http_post(
                    port(),
                    "/login",
                    "username=admin&password=" + urlencode(password) + "&csrf=" + nonce,
                    nonce_cookie);
                if (login.status != 303) {
                    throw std::runtime_error("bootstrap login failed");
                }
                return cookie_from_set_cookie(login.header("Set-Cookie"));
            }
    };

} // namespace

TEST_CASE("Config::to_json redacts secrets")
{
    Config cfg                = make_test_config();
    cfg.alerts.webhook_url    = "https://hooks.example.com/secret";
    cfg.alerts.email.password = "smtp-password";
    std::string json          = to_json(cfg, true);
    CHECK(json.find("secret") == std::string::npos);
    CHECK(json.find("***REDACTED***") != std::string::npos);
    CHECK(json.find("smtp-password") == std::string::npos);
}

TEST_CASE("Config::to_json includes all sections when not redacting")
{
    Config cfg       = make_test_config();
    std::string json = to_json(cfg, false);
    CHECK(json.find("webhook_url") != std::string::npos);
    CHECK(json.find("services") != std::string::npos);
    CHECK(json.find("flap") != std::string::npos);
}

TEST_CASE("Config::validate_from_form accepts valid service form")
{
    FormParams form = {
        {"id", "web"},
        {"name", "Web"},
        {"type", "http"},
        {"target", "https://example.com"},
        {"interval_seconds", "30"},
        {"timeout_seconds", "10"}};
    auto result = validate_from_form(form);
    CHECK(result.ok == true);
}

TEST_CASE("Config::validate_from_form rejects negative interval")
{
    FormParams form = {
        {"id", "web"},
        {"name", "Web"},
        {"type", "http"},
        {"target", "https://example.com"},
        {"interval_seconds", "-5"},
        {"timeout_seconds", "10"}};
    auto result = validate_from_form(form);
    CHECK((result.ok) == (false));
    CHECK((result.error_field) == ("interval_seconds"));
}

// ===== Task 2: Config Routes Infrastructure + Auth Gate =====

TEST_CASE("GET /admin/config redirects unauthenticated to /login")
{
    TestServer ts;
    auto resp = http_get(ts.port(), "/admin/config");
    CHECK((resp.status) == (303));
    CHECK(resp.header("Location").find("/login") != std::string::npos);
}

TEST_CASE("GET /admin/config redirects must_change_password to /admin/password")
{
    TestServer ts;
    auto session = ts.login_as_admin_must_change();
    auto resp    = http_get(ts.port(), "/admin/config", session);
    CHECK((resp.status) == (303));
    CHECK(resp.header("Location").find("/admin/password") != std::string::npos);
}

TEST_CASE("POST /admin/config/web without CSRF returns 403")
{
    TestServer ts;
    auto session = ts.login_as_admin();
    auto resp    = http_post(ts.port(), "/admin/config/web", "bind=0.0.0.0", session);
    CHECK((resp.status) == (403));
    CHECK(resp.body.find("Invalid CSRF token") != std::string::npos);
}

TEST_CASE("POST /admin/config/web with wrong CSRF returns 403")
{
    TestServer ts;
    auto session = ts.login_as_admin();
    auto resp    = http_post(ts.port(), "/admin/config/web", "bind=0.0.0.0&csrf=wrong", session);
    CHECK((resp.status) == (403));
}

// ===== Task 3: Services Config Form (List + Add/Edit/Delete) =====

TEST_CASE("GET /admin/config/services lists services with edit/delete links")
{
    TestServer ts;
    auto session = ts.login_as_admin();
    auto resp    = http_get(ts.port(), "/admin/config/services", session);
    CHECK((resp.status) == (200));
    CHECK(resp.body.find("web") != std::string::npos);
    CHECK(resp.body.find("/edit") != std::string::npos);
    CHECK(resp.body.find("/delete") != std::string::npos);
}

TEST_CASE("GET /admin/config/services/new renders empty form")
{
    TestServer ts;
    auto session = ts.login_as_admin();
    auto resp    = http_get(ts.port(), "/admin/config/services/new", session);
    CHECK((resp.status) == (200));
    CHECK(resp.body.find("name=\"id\"") != std::string::npos);
    CHECK(resp.body.find("name=\"type\"") != std::string::npos);
}

TEST_CASE("POST /admin/config/services/new creates service")
{
    TestServer ts;
    auto session = ts.login_as_admin();

    // Get the new form first to extract CSRF
    auto new_form    = http_get(ts.port(), "/admin/config/services/new", session);
    std::string csrf = extract_hidden(new_form.body, "csrf");

    FormParams form = {
        {"id", "api"},
        {"name", "API"},
        {"type", "http"},
        {"target", "https://api.example.com/health"},
        {"interval_seconds", "60"},
        {"timeout_seconds", "5"},
        {"csrf", csrf}};

    std::string body;
    for (auto const& [k, v] : form) {
        if (!body.empty())
            body += "&";
        body += k + "=" + urlencode(v);
    }

    auto resp = http_post(ts.port(), "/admin/config/services/new", body, session);
    CHECK((resp.status) == (303)); // redirect to list

    // Verify persisted
    Config cfg = load_config(ts.data_dir() + "/config.json");
    CHECK((cfg.services.size()) == (2));
    CHECK((cfg.services[1]->id) == ("api"));
}

TEST_CASE("POST /admin/config/services/new rejects duplicate id")
{
    TestServer ts;
    auto session = ts.login_as_admin();

    // Get the new form first to extract CSRF
    auto new_form    = http_get(ts.port(), "/admin/config/services/new", session);
    std::string csrf = extract_hidden(new_form.body, "csrf");

    FormParams form = {
        {"id", "web"},
        {"name", "Web"},
        {"type", "http"},
        {"target", "https://example.com"},
        {"interval_seconds", "30"},
        {"timeout_seconds", "10"},
        {"csrf", csrf}};

    std::string body;
    for (auto const& [k, v] : form) {
        if (!body.empty())
            body += "&";
        body += k + "=" + urlencode(v);
    }

    auto resp = http_post(ts.port(), "/admin/config/services/new", body, session);
    CHECK((resp.status) == (200)); // re-render with error
    CHECK(resp.body.find("duplicate") != std::string::npos);
}

TEST_CASE("POST /admin/config/services/{id}/edit updates service")
{
    TestServer ts;
    auto session = ts.login_as_admin();

    // First create a service to edit via the API
    auto new_form    = http_get(ts.port(), "/admin/config/services/new", session);
    std::string csrf = extract_hidden(new_form.body, "csrf");

    FormParams create_form = {
        {"id", "api"},
        {"name", "API"},
        {"type", "http"},
        {"target", "https://api.example.com/health"},
        {"interval_seconds", "60"},
        {"timeout_seconds", "5"},
        {"csrf", csrf}};

    std::string create_body;
    for (auto const& [k, v] : create_form) {
        if (!create_body.empty())
            create_body += "&";
        create_body += k + "=" + urlencode(v);
    }
    auto create_resp = http_post(ts.port(), "/admin/config/services/new", create_body, session);
    CHECK((create_resp.status) == (303));

    // Get the edit form to extract CSRF
    auto edit_form        = http_get(ts.port(), "/admin/config/services/api/edit", session);
    std::string edit_csrf = extract_hidden(edit_form.body, "csrf");

    FormParams form = {
        {"id", "api"},
        {"name", "Web Updated"},
        {"type", "http"},
        {"target", "https://example.com/health"},
        {"interval_seconds", "45"},
        {"timeout_seconds", "8"},
        {"csrf", edit_csrf}};

    std::string body;
    for (auto const& [k, v] : form) {
        if (!body.empty())
            body += "&";
        body += k + "=" + urlencode(v);
    }

    auto resp = http_post(ts.port(), "/admin/config/services/api/edit", body, session);
    CHECK((resp.status) == (303));

    Config cfg2 = load_config(ts.data_dir() + "/config.json");
    // Find the "api" service (should be at index 1, after "web")
    auto api_it = std::find_if(cfg2.services.begin(), cfg2.services.end(), [](auto const & svc) {
        return svc->id == "api";
    });
    REQUIRE(api_it != cfg2.services.end());
    CHECK(((*api_it)->name) == ("Web Updated"));
    CHECK(((*api_it)->interval) == (45));
}

TEST_CASE("POST /admin/config/services/{id}/delete removes service")
{
    TestServer ts;
    auto session = ts.login_as_admin();

    // First create a service to delete via the API
    auto new_form    = http_get(ts.port(), "/admin/config/services/new", session);
    std::string csrf = extract_hidden(new_form.body, "csrf");

    FormParams create_form = {
        {"id", "api"},
        {"name", "API"},
        {"type", "http"},
        {"target", "https://api.example.com/health"},
        {"interval_seconds", "60"},
        {"timeout_seconds", "5"},
        {"csrf", csrf}};

    std::string create_body;
    for (auto const& [k, v] : create_form) {
        if (!create_body.empty())
            create_body += "&";
        create_body += k + "=" + urlencode(v);
    }
    auto create_resp = http_post(ts.port(), "/admin/config/services/new", create_body, session);
    CHECK((create_resp.status) == (303));

    // Get the list page to extract CSRF
    auto list_page          = http_get(ts.port(), "/admin/config/services", session);
    std::string delete_csrf = extract_hidden(list_page.body, "csrf");

    FormParams form = {{"csrf", delete_csrf}};
    std::string body;
    for (auto const& [k, v] : form) {
        if (!body.empty())
            body += "&";
        body += k + "=" + urlencode(v);
    }

    auto resp = http_post(ts.port(), "/admin/config/services/api/delete", body, session);
    CHECK((resp.status) == (303));

    Config cfg2 = load_config(ts.data_dir() + "/config.json");
    CHECK((cfg2.services.size()) == (1));
}

// ===== Task 4: Alerts Config Form =====

TEST_CASE("alerts_get_form_renders_webhook_email")
{
    TestServer ts;
    auto session = ts.login_as_admin();
    auto resp    = http_get(ts.port(), "/admin/config/alerts", session);
    CHECK((resp.status) == (200));
    CHECK(resp.body.find("name=\"webhook_url\"") != std::string::npos);
    CHECK(resp.body.find("name=\"email.enabled\"") != std::string::npos);
    CHECK(resp.body.find("name=\"email.password\"") != std::string::npos);
    CHECK(resp.body.find("••••••") != std::string::npos); // masked
}

TEST_CASE("alerts_post_updates_webhook_and_email")
{
    TestServer ts;
    auto session = ts.login_as_admin();
    // First GET the form to extract CSRF
    auto form_resp   = http_get(ts.port(), "/admin/config/alerts", session);
    std::string csrf = extract_hidden(form_resp.body, "csrf");

    // Build form body
    std::string body;
    for (auto const& [k, v] : FormParams{
             {"enabled", "on"},
             {"webhook_url", "https://hooks.new/target"},
             {"on_down", "on"},
             {"on_recovery", "on"},
             {"on_maintenance", ""},
             {"timeout_seconds", "15"},
             {"max_retries", "3"},
             {"email.enabled", "on"},
             {"email.starttls", "on"},
             {"email.smtp_url", "smtp://smtp.example.com:587"},
             {"email.from", "alerts@example.com"},
             {"email.to", "ops@example.com"},
             {"email.username", "alerts@example.com"},
             {"email.password", "new-secret"},
             {"csrf", csrf}}) {
        if (!body.empty())
            body += "&";
        body += k + "=" + urlencode(v);
    }
    auto resp = http_post(ts.port(), "/admin/config/alerts", body, session);
    CHECK((resp.status) == (303));
    Config cfg = load_config(ts.data_dir() + "/config.json");
    CHECK((cfg.alerts.webhook_url) == ("https://hooks.new/target"));
    CHECK((cfg.alerts.email.password) == ("new-secret"));
}

TEST_CASE("alerts_post_blank_password_keeps_existing")
{
    TestServer ts;
    auto session = ts.login_as_admin();
    // First GET the form to extract CSRF
    auto form_resp   = http_get(ts.port(), "/admin/config/alerts", session);
    std::string csrf = extract_hidden(form_resp.body, "csrf");

    // Build form body - provide all required email fields but leave password blank
    std::string body;
    for (auto const& [k, v] : FormParams{
             {"enabled", "on"},
             {"webhook_url", "https://hooks.example.com"},
             {"on_down", "on"},
             {"on_recovery", "on"},
             {"on_maintenance", ""},
             {"timeout_seconds", "15"},
             {"max_retries", "3"},
             {"email.enabled", "on"},
             {"email.starttls", "on"},
             {"email.smtp_url", "smtp://smtp.example.com:587"},
             {"email.from", "alerts@example.com"},
             {"email.to", "ops@example.com"},
             {"email.username", "alerts@example.com"},
             {"email.password", ""}, // blank = keep
             {"csrf", csrf}}) {
        if (!body.empty())
            body += "&";
        body += k + "=" + urlencode(v);
    }
    auto resp = http_post(ts.port(), "/admin/config/alerts", body, session);
    CHECK((resp.status) == (303));
    Config cfg = load_config(ts.data_dir() + "/config.json");
    CHECK((cfg.alerts.email.password) == ("original-secret")); // unchanged
}

// ===== Task 5: Web Config Form =====

TEST_CASE("GET /admin/config/web renders web settings with restart badges")
{
    TestServer ts;
    auto session = ts.login_as_admin();
    auto resp    = http_get(ts.port(), "/admin/config/web", session);
    CHECK((resp.status) == (200));
    CHECK(resp.body.find("name=\"bind\"") != std::string::npos);
    CHECK(resp.body.find("name=\"port\"") != std::string::npos);
    CHECK(resp.body.find("Restart required") != std::string::npos); // badge
}

TEST_CASE("POST /admin/config/web updates bind/port shows restart banner")
{
    TestServer ts;
    auto session = ts.login_as_admin();
    // First GET the form to extract CSRF
    auto form_resp   = http_get(ts.port(), "/admin/config/web", session);
    std::string csrf = extract_hidden(form_resp.body, "csrf");

    // Build form body
    std::string body;
    for (auto const& [k, v] : FormParams{
             {"enabled", "on"},
             {"bind", "0.0.0.0"},
             {"port", "9090"},
             {"static_dir", ""},
             {"refresh_seconds", "30"},
             {"secure_cookies", "on"},
             {"allowed_origin", "https://status.example.com"},
             {"csrf", csrf}}) {
        if (!body.empty())
            body += "&";
        body += k + "=" + urlencode(v);
    }
    auto resp = http_post(ts.port(), "/admin/config/web", body, session);
    CHECK((resp.status) == (303));
    Config cfg = load_config(ts.data_dir() + "/config.json");
    CHECK((cfg.web.bind) == ("0.0.0.0"));
    CHECK((cfg.web.port) == (9090));
    CHECK((cfg.web.secure_cookies) == (true));
    // Next GET shows restart banner - follow the redirect
    std::string location = resp.header("Location");
    // The Location header might be a full URL or just a path
    std::string path = location;
    if (path.find("://") != std::string::npos) {
        // Extract path from URL
        size_t pos = path.find('/', path.find("://") + 3);
        if (pos != std::string::npos) {
            path = path.substr(pos);
        } else {
            path = "/";
        }
    }
    // Enabling secure cookies renames the session cookie; the POST response
    // re-issues it under the new name, so follow the redirect with that one.
    std::string next_session     = session;
    std::string const set_cookie = resp.header("Set-Cookie");
    if (!set_cookie.empty()) {
        next_session = set_cookie.substr(0, set_cookie.find(';'));
    }
    auto resp2 = http_get(ts.port(), path, next_session);
    CHECK(resp2.body.find("Restart required") != std::string::npos);
}

// ===== Task 6: History + Flap Config Forms =====

TEST_CASE("GET /admin/config/history renders retention form")
{
    TestServer ts;
    auto session = ts.login_as_admin();
    auto resp    = http_get(ts.port(), "/admin/config/history", session);
    CHECK((resp.status) == (200));
    CHECK(resp.body.find("check_history_retention_days") != std::string::npos);
    CHECK(resp.body.find("max_check_results") != std::string::npos);
    CHECK(resp.body.find("cleanup_interval_seconds") != std::string::npos);
}

TEST_CASE("POST /admin/config/history updates retention settings")
{
    TestServer ts;
    auto session = ts.login_as_admin();

    // First GET the form to extract CSRF
    auto form_resp   = http_get(ts.port(), "/admin/config/history", session);
    std::string csrf = extract_hidden(form_resp.body, "csrf");

    FormParams form = {
        {"check_history_retention_days", "180"},
        {"max_check_results", "50000"},
        {"cleanup_interval_seconds", "7200"},
        {"csrf", csrf}};

    std::string body;
    for (auto const& [k, v] : form) {
        if (!body.empty())
            body += "&";
        body += k + "=" + urlencode(v);
    }

    auto resp = http_post(ts.port(), "/admin/config/history", body, session);
    CHECK((resp.status) == (303));
    Config cfg = load_config(ts.data_dir() + "/config.json");
    CHECK((cfg.history.check_history_retention_days) == (180));
    CHECK((cfg.history.max_check_results) == (50000));
    CHECK((cfg.history.cleanup_interval_seconds) == (7200));
}

TEST_CASE("GET /admin/config/flap renders flap detection form")
{
    TestServer ts;
    auto session = ts.login_as_admin();
    auto resp    = http_get(ts.port(), "/admin/config/flap", session);
    CHECK((resp.status) == (200));
    CHECK(resp.body.find("window_seconds") != std::string::npos);
    CHECK(resp.body.find("start_threshold") != std::string::npos);
    CHECK(resp.body.find("stability_seconds") != std::string::npos);
    CHECK(resp.body.find("enabled") != std::string::npos);
}

TEST_CASE("POST /admin/config/flap updates flap detection settings")
{
    TestServer ts;
    auto session = ts.login_as_admin();

    // First GET the form to extract CSRF
    auto form_resp   = http_get(ts.port(), "/admin/config/flap", session);
    std::string csrf = extract_hidden(form_resp.body, "csrf");

    FormParams form = {
        {"enabled", "on"},
        {"window_seconds", "600"},
        {"start_threshold", "4"},
        {"stability_seconds", "300"},
        {"csrf", csrf}};

    std::string body;
    for (auto const& [k, v] : form) {
        if (!body.empty())
            body += "&";
        body += k + "=" + urlencode(v);
    }

    auto resp = http_post(ts.port(), "/admin/config/flap", body, session);
    CHECK((resp.status) == (303));
    Config cfg = load_config(ts.data_dir() + "/config.json");
    CHECK(cfg.flap.enabled == true);
    CHECK((cfg.flap.window_seconds) == (600));
    CHECK((cfg.flap.start_threshold) == (4));
    CHECK((cfg.flap.stability_seconds) == (300));
}

TEST_CASE("POST /admin/config/flap validates window_seconds > stability_seconds")
{
    TestServer ts;
    auto session = ts.login_as_admin();

    // First GET the form to extract CSRF
    auto form_resp   = http_get(ts.port(), "/admin/config/flap", session);
    std::string csrf = extract_hidden(form_resp.body, "csrf");

    // window_seconds (100) < stability_seconds (200) should fail
    FormParams form = {
        {"enabled", "on"},
        {"window_seconds", "100"},
        {"start_threshold", "3"},
        {"stability_seconds", "200"},
        {"csrf", csrf}};

    std::string body;
    for (auto const& [k, v] : form) {
        if (!body.empty())
            body += "&";
        body += k + "=" + urlencode(v);
    }

    auto resp = http_post(ts.port(), "/admin/config/flap", body, session);
    CHECK((resp.status) == (200)); // re-render with error
    CHECK(resp.body.find("window_seconds") != std::string::npos);
    // Config should not be changed
    Config cfg = load_config(ts.data_dir() + "/config.json");
    CHECK((cfg.flap.window_seconds) == (900));    // original value
    CHECK((cfg.flap.stability_seconds) == (600)); // original value
}
