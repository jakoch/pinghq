// Copyright 2026 Jens A. Koch.
// SPDX-License-Identifier: MIT
// This file is part of jakoch/pinghq.

#include <catch2/catch_test_macros.hpp>

#include <map>
#include <memory>
#include <string>

#include "core/config/Config.h"
#include "core/config/Service.h"

namespace
{

    using Form = std::map<std::string, std::string>;

    void check_error(Form const & form, std::string const & field)
    {
        ConfigValidation const result = validate_from_form(form);
        CHECK_FALSE(result.ok);
        CHECK((result.error_field) == (field));
        CHECK_FALSE(result.error_message.empty());
    }

    void check_ok(Form const & form)
    {
        ConfigValidation const result = validate_from_form(form);
        CHECK(result.ok);
        CHECK(result.error_field.empty());
        CHECK(result.error_message.empty());
    }

    Form service_form()
    {
        return {
            {"id", "web"},
            {"name", "Web"},
            {"type", "http"},
            {"target", "https://example.com"},
            {"interval_seconds", "30"},
            {"timeout_seconds", "10"},
        };
    }

} // namespace

TEST_CASE("to_json renders every optional section and service field")
{
    Config cfg;
    cfg.data_dir            = "./data";
    cfg.web.enabled         = true;
    cfg.web.bind            = "0.0.0.0";
    cfg.web.port            = 9090;
    cfg.web.static_dir      = "/tmp";
    cfg.web.refresh_seconds = 15;
    cfg.web.secure_cookies  = true;
    cfg.web.allowed_origin  = "https://example.com";

    OidcProvider provider;
    provider.name          = "Example";
    provider.issuer        = "https://issuer.example.com";
    provider.client_id     = "client";
    provider.client_secret = "secret";
    provider.scopes        = {"openid", "email"};
    provider.button_text   = "Sign in";
    provider.button_color  = "#123456";
    cfg.auth.oidc_providers.push_back(provider);
    provider.scopes = {"openid"};
    cfg.auth.oidc_providers.push_back(provider);
    cfg.auth.github_provider   = GithubProvider{.client_id = "gh-client", .client_secret = "gh-secret"};
    cfg.auth.external_base_url = "https://pinghq.example.com";
    cfg.auth.trusted_proxies   = {"10.0.0.1", "10.0.0.2"};

    cfg.alerts.enabled         = true;
    cfg.alerts.webhook_url     = "";
    cfg.alerts.email.enabled   = true;
    cfg.alerts.email.starttls  = true;
    cfg.alerts.email.smtp_url  = "smtp://mail.example.com:587";
    cfg.alerts.email.from      = "alerts@example.com";
    cfg.alerts.email.to        = "ops@example.com";
    cfg.alerts.email.username  = "alerts";
    cfg.alerts.email.password  = "secret";
    cfg.alerts.timeout_seconds = 5;
    cfg.alerts.max_retries     = 1;

    cfg.flap.enabled           = false;
    cfg.flap.window_seconds    = 60;
    cfg.flap.start_threshold   = 4;
    cfg.flap.stability_seconds = 30;

    cfg.history.check_history_retention_days = 7;
    cfg.history.max_check_results            = 500;
    cfg.history.cleanup_interval_seconds     = 120;
    cfg.incidents.incident_retention_days    = 30;
    cfg.incidents.max_closed_incidents       = 10;
    cfg.incidents.cleanup_interval_seconds   = 60;

    cfg.worker_threads   = 4;
    cfg.default_interval = 45;
    cfg.max_cycles       = 3;

    auto escaped                   = std::make_shared<Service>();
    escaped->id                    = "svc\"\\\b\f\n\r\t\x01";
    escaped->name                  = "Escaped";
    escaped->type                  = CheckType::Http;
    escaped->target                = "https://example.com/path";
    escaped->method                = "POST";
    escaped->port                  = 8443;
    escaped->expected_status_codes = {200, 404};
    escaped->tags                  = {"edge", "eu"};
    escaped->maintenance           = true;

    auto tcp  = std::make_shared<Service>();
    tcp->id   = "tcp";
    tcp->type = CheckType::Tcp;

    auto icmp  = std::make_shared<Service>();
    icmp->id   = "icmp";
    icmp->type = CheckType::Icmp;

    auto custom  = std::make_shared<Service>();
    custom->id   = "custom";
    custom->type = CheckType::Custom;

    cfg.services = {escaped, tcp, icmp, custom};

    std::string const json = to_json(cfg, false);

    CHECK(json.contains("\"type\": \"http\""));
    CHECK(json.contains("\"type\": \"tcp\""));
    CHECK(json.contains("\"type\": \"icmp\""));
    CHECK(json.contains("\"type\": \"custom\""));
    CHECK(json.contains("\"method\": \"POST\""));
    CHECK(json.contains("\"port\": 8443"));
    CHECK(json.contains("\"expected_status_codes\": [200, 404]"));
    CHECK(json.contains("\"tags\": [\"edge\", \"eu\"]"));
    CHECK(json.contains("\"maintenance\": true"));
    CHECK(json.contains("\\u0001"));
    CHECK(json.contains("\"max_cycles\": 3"));
    CHECK(json.contains("\"github_provider\""));
}

TEST_CASE("validate_from_form checks the service section")
{
    check_ok(service_form());

    Form form = service_form();
    form.erase("id");
    check_error(form, "id");

    form = service_form();
    form.erase("name");
    check_error(form, "name");

    form         = service_form();
    form["type"] = "ftp";
    check_error(form, "type");

    form = service_form();
    form.erase("target");
    check_error(form, "target");

    form           = service_form();
    form["target"] = "not-a-url";
    check_error(form, "target");

    form           = service_form();
    form["type"]   = "tcp";
    form["target"] = "example.com";
    check_error(form, "target");

    form           = service_form();
    form["type"]   = "tcp";
    form["target"] = ":443";
    check_error(form, "target");

    form           = service_form();
    form["type"]   = "tcp";
    form["target"] = "example.com:0";
    check_error(form, "target");

    form           = service_form();
    form["type"]   = "tcp";
    form["target"] = "example.com:443";
    check_ok(form);

    form           = service_form();
    form["type"]   = "icmp";
    form["target"] = "bad host";
    check_error(form, "target");

    form           = service_form();
    form["type"]   = "icmp";
    form["target"] = "192.168.1.1";
    check_ok(form);

    form           = service_form();
    form["type"]   = "icmp";
    form["target"] = "host_name";
    check_error(form, "target");

    form           = service_form();
    form["type"]   = "custom";
    form["target"] = "true";
    check_ok(form);

    form = service_form();
    form.erase("interval_seconds");
    check_error(form, "interval_seconds");

    form                     = service_form();
    form["interval_seconds"] = "abc";
    check_error(form, "interval_seconds");

    form                     = service_form();
    form["interval_seconds"] = "0";
    check_error(form, "interval_seconds");

    form = service_form();
    form.erase("timeout_seconds");
    check_error(form, "timeout_seconds");

    form                    = service_form();
    form["timeout_seconds"] = "abc";
    check_error(form, "timeout_seconds");
}

TEST_CASE("validate_from_form checks the alerts section")
{
    check_error({{"enabled", "on"}, {"webhook_url", ""}}, "webhook_url");
    check_error({{"enabled", "on"}, {"webhook_url", "not-a-url"}}, "webhook_url");
    check_error(
        {{"enabled", "on"}, {"webhook_url", "https://example.com"}, {"timeout_seconds", "0"}}, "timeout_seconds");
    check_error({{"enabled", "on"}, {"webhook_url", "https://example.com"}, {"max_retries", "6"}}, "max_retries");

    // Alerts disabled: the section is skipped and the form is accepted.
    check_ok({{"enabled", "off"}, {"webhook_url", "https://example.com"}});
    // "enabled" alone is not a recognized alerts section.
    check_error({{"enabled", "on"}}, "form");

    Form email{
        {"enabled", "on"},
        {"webhook_url", "https://example.com"},
        {"email.enabled", "on"},
    };
    check_error(email, "email.smtp_url");

    email["email.smtp_url"] = "not-a-url";
    check_error(email, "email.smtp_url");

    email["email.smtp_url"] = "smtp://mail.example.com";
    check_error(email, "email.from");

    email["email.from"] = "not-an-address";
    check_error(email, "email.from");

    email["email.from"] = "alerts@example.com";
    check_error(email, "email.to");

    email["email.to"] = "not-an-address";
    check_error(email, "email.to");

    email["email.to"]       = "ops@example.com";
    email["email.password"] = "secret";
    check_error(email, "email.username");

    email["email.username"] = "user\"";
    email["email.password"] = "secret";
    check_error(email, "email.username");

    email["email.username"] = "user";
    email["email.password"] = "sec\nret";
    check_error(email, "email.password");

    email["email.password"] = "secret";
    check_ok(email);
}

TEST_CASE("validate_from_form checks the web section")
{
    check_error({{"web.port", "8080"}}, "bind");
    check_error({{"bind", "127.0.0.1"}, {"port", "-1"}}, "port");
    check_error({{"bind", "127.0.0.1"}, {"port", "70000"}}, "port");
    check_error({{"bind", "127.0.0.1"}, {"refresh_seconds", "-1"}}, "refresh_seconds");
    check_error({{"bind", "127.0.0.1"}, {"static_dir", "/definitely/not/here"}}, "static_dir");
    check_error({{"bind", "127.0.0.1"}, {"allowed_origin", "ftp://example.com"}}, "allowed_origin");

    check_ok(
        {{"bind", "127.0.0.1"},
         {"port", "8080"},
         {"refresh_seconds", "30"},
         {"static_dir", "."},
         {"allowed_origin", "https://example.com:8080"}});
    check_ok({{"web.bind", "0.0.0.0"}, {"web.port", "80"}, {"web.refresh_seconds", "5"}});
}

TEST_CASE("validate_from_form checks the flap, history and incidents sections")
{
    check_error({{"window_seconds", "0"}}, "window_seconds");
    check_error({{"start_threshold", "1"}}, "start_threshold");
    check_error({{"stability_seconds", "0"}}, "stability_seconds");
    check_ok({{"flap.window_seconds", "60"}, {"flap.start_threshold", "3"}, {"flap.stability_seconds", "30"}});
    check_ok({{"window_seconds", "60"}, {"start_threshold", "3"}, {"stability_seconds", "30"}});

    check_error({{"check_history_retention_days", "36501"}}, "check_history_retention_days");
    check_error({{"max_check_results", "-1"}}, "max_check_results");
    check_error({{"cleanup_interval_seconds", "0"}}, "cleanup_interval_seconds");
    check_ok(
        {{"history.check_history_retention_days", "30"},
         {"history.max_check_results", "1000"},
         {"history.cleanup_interval_seconds", "60"}});
    check_ok(
        {{"check_history_retention_days", "30"}, {"max_check_results", "1000"}, {"cleanup_interval_seconds", "60"}});

    check_error({{"incidents.incident_retention_days", "36501"}}, "incidents.incident_retention_days");
    check_error({{"incidents.max_closed_incidents", "-1"}}, "incidents.max_closed_incidents");
    check_error({{"incidents.cleanup_interval_seconds", "0"}}, "incidents.cleanup_interval_seconds");
    check_ok(
        {{"incidents.incident_retention_days", "30"},
         {"incidents.max_closed_incidents", "10"},
         {"incidents.cleanup_interval_seconds", "60"}});
}

TEST_CASE("validate_from_form checks the scalar sections")
{
    check_error({{"worker_threads", "0"}}, "worker_threads");
    check_ok({{"worker_threads", "4"}});
    check_ok({{"worker_threads", "abc"}}); // unparsable values are ignored
    check_error({{"default_interval", "0"}}, "default_interval");
    check_ok({{"default_interval", "60"}});
    check_ok({{"default_interval", "abc"}});
    check_error({}, "form");
}
