// Copyright 2026 Jens A. Koch.
// SPDX-License-Identifier: MIT
// This file is part of jakoch/pinghq.

#include "Config.h"

#include <charconv>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <ios>
#include <iterator>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <regex>
#include <sstream>
#include <string>
#include <string_view>
#include <system_error>
#include <unordered_map>
#include <utility>
#include <vector>

#include <fmt/format.h>
#include <simdjson.h>

#include "core/config/Service.h"
#include "core/os/VarargsShims.h"

namespace
{

    using simdjson::ondemand::array;
    using simdjson::ondemand::object;
    using simdjson::ondemand::value;

    [[noreturn]] void fail(std::string const & field, std::string const & detail)
    {
        throw ConfigError(field + ": " + detail);
    }

    // Helper to create static regex without exit-time destructor warnings.
    // Uses a map to store different regex patterns by their string representation.
    inline std::regex const & make_static_regex(std::string const & pattern_str)
    {
        static auto* patterns = new std::unordered_map<std::string, std::unique_ptr<std::regex>>();
        auto it               = patterns->find(pattern_str);
        if (it != patterns->end()) {
            return *it->second;
        }
        auto regex_ptr           = std::make_unique<std::regex>(pattern_str);
        auto const & ref         = *regex_ptr;
        (*patterns)[pattern_str] = std::move(regex_ptr);
        return ref;
    }

    std::string field_name(std::string_view key, std::string const & prefix)
    {
        return prefix.empty() ? std::string(key) : prefix + std::string(key);
    }

    std::string describe(simdjson::error_code error)
    {
        return simdjson::error_message(error);
    }

    int to_int(int64_t number, std::string const & field)
    {
        if (number < std::numeric_limits<int>::min() || number > std::numeric_limits<int>::max()) {
            fail(field, "integer is out of range");
        }
        return static_cast<int>(number);
    }

    std::string require_string(object& obj, std::string_view key)
    {
        value field;
        auto error = obj.find_field_unordered(key).get(field);
        if (error == simdjson::NO_SUCH_FIELD) {
            fail(std::string(key), "missing required field");
        }
        if (error != simdjson::SUCCESS) {
            fail(std::string(key), "invalid value: " + describe(error));
        }

        std::string_view text;
        error = field.get_string().get(text);
        if (error != simdjson::SUCCESS) {
            fail(std::string(key), "must be a string");
        }
        if (text.empty()) {
            fail(std::string(key), "must not be empty");
        }
        return std::string(text);
    }

    std::optional<std::string> optional_string(object& obj, std::string_view key)
    {
        value field;
        auto error = obj.find_field_unordered(key).get(field);
        if (error == simdjson::NO_SUCH_FIELD) {
            return std::nullopt;
        }
        if (error != simdjson::SUCCESS) {
            fail(std::string(key), "invalid value: " + describe(error));
        }

        std::string_view text;
        error = field.get_string().get(text);
        if (error != simdjson::SUCCESS) {
            fail(std::string(key), "must be a string");
        }
        return std::string(text);
    }

    // Like optional_string, but accepts an empty string (e.g. a disabled
    // webhook_url) and can prefix error field names with a section name.
    std::optional<std::string> optional_string_or_empty(
        object& obj, std::string_view key, std::string const & prefix = {})
    {
        value field;
        auto error = obj.find_field_unordered(key).get(field);
        if (error == simdjson::NO_SUCH_FIELD) {
            return std::nullopt;
        }
        if (error != simdjson::SUCCESS) {
            fail(field_name(key, prefix), "invalid value: " + describe(error));
        }

        std::string_view text;
        error = field.get_string().get(text);
        if (error != simdjson::SUCCESS) {
            fail(field_name(key, prefix), "must be a string");
        }
        return std::string(text);
    }

    std::optional<bool> optional_bool(object& obj, std::string_view key, std::string const & prefix = {})
    {
        value field;
        auto error = obj.find_field_unordered(key).get(field);
        if (error == simdjson::NO_SUCH_FIELD) {
            return std::nullopt;
        }
        if (error != simdjson::SUCCESS) {
            fail(field_name(key, prefix), "invalid value: " + describe(error));
        }

        bool result = false;
        error       = field.get_bool().get(result);
        if (error != simdjson::SUCCESS) {
            fail(field_name(key, prefix), "must be a boolean");
        }
        return result;
    }

    std::optional<int> optional_int(object& obj, std::string_view key, std::string const & prefix = {})
    {
        value field;
        auto error = obj.find_field_unordered(key).get(field);
        if (error == simdjson::NO_SUCH_FIELD) {
            return std::nullopt;
        }
        if (error != simdjson::SUCCESS) {
            fail(field_name(key, prefix), "invalid value: " + describe(error));
        }

        int64_t number = 0;
        error          = field.get_int64().get(number);
        if (error != simdjson::SUCCESS) {
            fail(field_name(key, prefix), "must be an integer");
        }
        return to_int(number, field_name(key, prefix));
    }

    std::vector<int> optional_int_array(object& obj, std::string_view key)
    {
        value field;
        auto error = obj.find_field_unordered(key).get(field);
        if (error == simdjson::NO_SUCH_FIELD) {
            return {};
        }
        if (error != simdjson::SUCCESS) {
            fail(std::string(key), "invalid value: " + describe(error));
        }

        array items;
        error = field.get(items);
        if (error != simdjson::SUCCESS) {
            fail(std::string(key), "must be an array");
        }

        std::vector<int> result;
        for (auto item : items) {
            int64_t number = 0;
            error          = item.get_int64().get(number);
            if (error != simdjson::SUCCESS) {
                fail(std::string(key), "must contain only integers");
            }
            result.push_back(to_int(number, std::string(key)));
        }
        return result;
    }

    std::vector<std::string> optional_string_array(object& obj, std::string_view key)
    {
        value field;
        auto error = obj.find_field_unordered(key).get(field);
        if (error == simdjson::NO_SUCH_FIELD) {
            return {};
        }
        if (error != simdjson::SUCCESS) {
            fail(std::string(key), "invalid value: " + describe(error));
        }

        array items;
        error = field.get(items);
        if (error != simdjson::SUCCESS) {
            fail(std::string(key), "must be an array");
        }

        std::vector<std::string> result;
        for (auto item : items) {
            std::string_view text;
            error = item.get_string().get(text);
            if (error != simdjson::SUCCESS) {
                fail(std::string(key), "must contain only strings");
            }
            result.emplace_back(text);
        }
        return result;
    }

    int positive_or(std::optional<int> const & value, int fallback, std::string const & field)
    {
        if (!value.has_value()) {
            return fallback;
        }
        if (*value <= 0) {
            fail(field, "must be positive");
        }
        return *value;
    }

    void validate_allowed_origin(std::string const & origin)
    {
        if (origin.empty()) {
            return;
        }

        if (!std::regex_match(origin, make_static_regex(R"(^(https?)://[A-Za-z0-9.-]+(:[0-9]{1,5})?$)"))) {
            fail("allowed_origin", "must be http(s)://host[:port] with no path, whitespace or wildcard");
        }

        auto const scheme_end            = origin.find("://");
        std::string_view const authority = std::string_view(origin).substr(scheme_end + 3);
        auto const colon                 = authority.find(':');
        if (colon != std::string_view::npos) {
            auto const port_text = authority.substr(colon + 1);
            int port             = 0;
            auto const result    = std::from_chars(port_text.data(), port_text.data() + port_text.size(), port);
            if (result.ec != std::errc() || result.ptr != port_text.data() + port_text.size() || port < 0 ||
                port > 65535) {
                fail("allowed_origin", "port must be in range 0..65535");
            }
        }
    }

    CheckType parse_type(std::string const & type)
    {
        if (type == "http") {
            return CheckType::Http;
        }
        if (type == "tcp") {
            return CheckType::Tcp;
        }
        if (type == "icmp") {
            return CheckType::Icmp;
        }
        if (type == "custom") {
            return CheckType::Custom;
        }
        fail("type", "unknown check type: " + type);
    }

    void parse_service(object& obj, Service& service, int default_interval)
    {
        service.id     = require_string(obj, "id");
        service.name   = require_string(obj, "name");
        service.type   = parse_type(require_string(obj, "type"));
        service.target = require_string(obj, "target");

        if (auto method = optional_string(obj, "method")) {
            service.method = std::move(*method);
        } else {
            service.method = "GET";
        }
        if (auto port = optional_int(obj, "port")) {
            service.port = *port;
        }
        service.interval = positive_or(optional_int(obj, "interval"), default_interval, "interval");
        if (auto timeout = optional_int(obj, "timeout")) {
            service.timeout = *timeout;
        }
        if (auto threshold = optional_int(obj, "failure_threshold")) {
            service.failure_threshold = *threshold;
        }
        service.expected_status_codes = optional_int_array(obj, "expected_status_codes");
        service.tags                  = optional_string_array(obj, "tags");

        if (service.timeout <= 0) {
            fail("timeout", "must be positive");
        }
        if (service.failure_threshold <= 0) {
            fail("failure_threshold", "must be positive");
        }
        if (auto maintenance = optional_bool(obj, "maintenance")) {
            service.maintenance       = *maintenance;
            service.is_in_maintenance = service.maintenance || service.incident_maintenance;
        }
    }

    void parse_web(object& root, WebConfig& web)
    {
        value web_value;
        auto error = root.find_field_unordered("web").get(web_value);
        if (error == simdjson::NO_SUCH_FIELD) {
            return;
        }
        if (error != simdjson::SUCCESS) {
            fail("web", "invalid value: " + describe(error));
        }

        object obj;
        error = web_value.get_object().get(obj);
        if (error != simdjson::SUCCESS) {
            fail("web", "must be a JSON object");
        }

        if (auto enabled = optional_bool(obj, "enabled")) {
            web.enabled = *enabled;
        }
        if (auto bind = optional_string(obj, "bind")) {
            if (bind->empty()) {
                fail("bind", "must not be empty");
            }
            web.bind = std::move(*bind);
        }
        if (auto port = optional_int(obj, "port")) {
            if (*port < 0 || *port > 65535) {
                fail("port", "must be in range 0..65535");
            }
            web.port = *port;
        }
        if (auto static_dir = optional_string(obj, "static_dir")) {
            if (!static_dir->empty()) {
                std::error_code ec;
                bool const is_dir = std::filesystem::is_directory(*static_dir, ec);
                if (ec || !is_dir) {
                    fail("static_dir", "directory does not exist: " + *static_dir);
                }
            }
            web.static_dir = std::move(*static_dir);
        }
        if (auto refresh = optional_int(obj, "refresh_seconds")) {
            if (*refresh < 0) {
                fail("refresh_seconds", "must not be negative");
            }
            web.refresh_seconds = *refresh;
        }
        if (auto secure_cookies = optional_bool(obj, "secure_cookies")) {
            web.secure_cookies = *secure_cookies;
        }
        if (auto allowed_origin = optional_string(obj, "allowed_origin")) {
            validate_allowed_origin(*allowed_origin);
            web.allowed_origin = std::move(*allowed_origin);
        }
    }

    std::string required_auth_string(object& obj, std::string_view key, std::string const & section)
    {
        auto value_opt = optional_string(obj, key);
        if (!value_opt || value_opt->empty()) {
            fail(section + "." + std::string(key), "is required and must not be empty");
        }
        return std::move(*value_opt);
    }

    std::string strip_trailing_slash(std::string url)
    {
        while (!url.empty() && url.back() == '/') {
            url.pop_back();
        }
        return url;
    }

    void validate_external_base_url(std::string const & url)
    {
        if (url.empty()) {
            return;
        }
        if (!url.starts_with("https://") || url.size() <= 8U) {
            fail("auth.external_base_url", "must be an https:// URL");
        }
        auto const rest = std::string_view(url).substr(8);
        if (rest.front() == '/' || rest.find_first_of(" \t\r\n") != std::string_view::npos) {
            fail("auth.external_base_url", "must be an https:// URL with a host");
        }
    }

    // OIDC issuers must be HTTPS. Plain HTTP is only tolerated for loopback
    // hosts so local development and tests can run without TLS.
    void validate_issuer(std::string const & issuer)
    {
        bool const https = issuer.starts_with("https://");
        bool const http  = issuer.starts_with("http://");
        if ((!https && !http) || issuer.find_first_of(" \t\r\n") != std::string::npos) {
            fail("auth.oidc_providers.issuer", "must be an https:// URL");
        }
        std::string_view const rest = std::string_view(issuer).substr(https ? 8 : 7);
        if (rest.empty() || rest.front() == '/') {
            fail("auth.oidc_providers.issuer", "must include a host");
        }
        if (http) {
            std::string_view const authority = rest.substr(0, rest.find('/'));
            std::string_view host            = authority;
            if (authority.starts_with('[')) {
                auto const close = authority.find(']');
                host             = close == std::string_view::npos ? authority : authority.substr(0, close + 1);
            } else if (auto const colon = authority.rfind(':'); colon != std::string_view::npos) {
                host = authority.substr(0, colon);
            }
            // Exact host comparison: "127.0.0.1.evil.com" must not pass.
            if (host != "127.0.0.1" && host != "localhost" && host != "[::1]" && host != "::1") {
                fail("auth.oidc_providers.issuer", "plain http is only allowed for loopback issuers");
            }
        }
    }

    // The provider button color is emitted into a CSS rule, so only a plain
    // hex color is accepted - never arbitrary CSS.
    void validate_button_color(std::string const & value)
    {
        if (value.empty()) {
            return;
        }
        std::smatch match;
        if (!std::regex_match(value, match, make_static_regex(R"(^#([0-9a-fA-F]{3}|[0-9a-fA-F]{6})$)"))) {
            fail("auth.oidc_providers.button_color", "must be a hex color like #4285F4");
        }
    }

    void validate_cidr(std::string const & value)
    {
        std::smatch match;
        if (!std::regex_match(
                value, match, make_static_regex(R"(^(\d{1,3})\.(\d{1,3})\.(\d{1,3})\.(\d{1,3})/(\d{1,2})$)"))) {
            fail("auth.trusted_proxies", "must be IPv4 CIDR notation");
        }
        for (std::size_t i = 1; i <= 4; ++i) {
            if (std::stoi(match.str(i)) > 255) {
                fail("auth.trusted_proxies", "invalid IPv4 address");
            }
        }
        if (std::stoi(match.str(5)) > 32) {
            fail("auth.trusted_proxies", "invalid CIDR prefix length");
        }
    }

    void parse_auth(object& root, AuthConfig& auth)
    {
        value auth_value;
        auto error = root.find_field_unordered("auth").get(auth_value);
        if (error == simdjson::NO_SUCH_FIELD) {
            return;
        }
        if (error != simdjson::SUCCESS) {
            fail("auth", "invalid value: " + describe(error));
        }
        object obj;
        error = auth_value.get_object().get(obj);
        if (error != simdjson::SUCCESS) {
            fail("auth", "must be a JSON object");
        }

        if (auto base_url = optional_string(obj, "external_base_url")) {
            validate_external_base_url(*base_url);
            auth.external_base_url = strip_trailing_slash(std::move(*base_url));
        }
        for (auto const & cidr : optional_string_array(obj, "trusted_proxies")) {
            validate_cidr(cidr);
            auth.trusted_proxies.push_back(cidr);
        }

        value providers;
        error = obj.find_field_unordered("oidc_providers").get(providers);
        if (error == simdjson::SUCCESS) {
            array items;
            error = providers.get(items);
            if (error != simdjson::SUCCESS) {
                fail("auth.oidc_providers", "must be an array");
            }
            for (auto item : items) {
                object p;
                error = item.get_object().get(p);
                if (error != simdjson::SUCCESS) {
                    fail("auth.oidc_providers", "entries must be objects");
                }
                OidcProvider provider;
                if (auto name = optional_string(p, "name")) {
                    provider.name = std::move(*name);
                }
                provider.issuer = required_auth_string(p, "issuer", "auth.oidc_providers");
                validate_issuer(provider.issuer);
                provider.issuer        = strip_trailing_slash(std::move(provider.issuer));
                provider.client_id     = required_auth_string(p, "client_id", "auth.oidc_providers");
                provider.client_secret = required_auth_string(p, "client_secret", "auth.oidc_providers");
                provider.scopes        = optional_string_array(p, "scopes");
                if (provider.scopes.empty()) {
                    provider.scopes = {"openid", "email", "profile"};
                }
                if (auto text = optional_string(p, "button_text")) {
                    provider.button_text = std::move(*text);
                }
                if (auto text = optional_string(p, "button_color")) {
                    provider.button_color = std::move(*text);
                    validate_button_color(provider.button_color);
                }
                auth.oidc_providers.push_back(std::move(provider));
            }
        } else if (error != simdjson::NO_SUCH_FIELD) {
            fail("auth.oidc_providers", "invalid value: " + describe(error));
        }

        value github;
        error = obj.find_field_unordered("github_provider").get(github);
        if (error == simdjson::SUCCESS) {
            object g;
            error = github.get_object().get(g);
            if (error != simdjson::SUCCESS) {
                fail("auth.github_provider", "must be a JSON object");
            }
            GithubProvider provider;
            provider.client_id     = required_auth_string(g, "client_id", "auth.github_provider");
            provider.client_secret = required_auth_string(g, "client_secret", "auth.github_provider");
            auth.github_provider   = std::move(provider);
        } else if (error != simdjson::NO_SUCH_FIELD) {
            fail("auth.github_provider", "invalid value: " + describe(error));
        }
    }

    void parse_history(object& root, HistoryConfig& history)
    {
        value v;
        auto error = root.find_field_unordered("history").get(v);
        if (error == simdjson::NO_SUCH_FIELD) {
            return;
        }
        if (error != simdjson::SUCCESS) {
            fail("history", "invalid value: " + describe(error));
        }
        object obj;
        error = v.get_object().get(obj);
        if (error != simdjson::SUCCESS) {
            fail("history", "must be a JSON object");
        }
        std::string const prefix = "history.";
        if (auto d = optional_int(obj, "check_history_retention_days", prefix)) {
            if (*d < 0 || *d > 36500) {
                fail("history.check_history_retention_days", "must be in range 0..36500");
            }
            history.check_history_retention_days = *d;
        }
        if (auto m = optional_int(obj, "max_check_results", prefix)) {
            if (*m < 0 || *m > 100000000) {
                fail("history.max_check_results", "must be in range 0..100000000");
            }
            history.max_check_results = *m;
        }
        if (auto i = optional_int(obj, "cleanup_interval_seconds", prefix)) {
            if (*i < 1 || *i > 86400) {
                fail("history.cleanup_interval_seconds", "must be in range 1..86400");
            }
            history.cleanup_interval_seconds = *i;
        }
    }

    void parse_incidents(object& root, IncidentRetention& incidents)
    {
        value v;
        auto error = root.find_field_unordered("incidents").get(v);
        if (error == simdjson::NO_SUCH_FIELD) {
            return;
        }
        if (error != simdjson::SUCCESS) {
            fail("incidents", "invalid value: " + describe(error));
        }
        object obj;
        error = v.get_object().get(obj);
        if (error != simdjson::SUCCESS) {
            fail("incidents", "must be a JSON object");
        }
        std::string const prefix = "incidents.";
        if (auto days = optional_int(obj, "incident_retention_days", prefix)) {
            if (*days < 0 || *days > 36500) {
                fail("incidents.incident_retention_days", "must be in range 0..36500");
            }
            incidents.incident_retention_days = *days;
        }
        if (auto max_closed = optional_int(obj, "max_closed_incidents", prefix)) {
            if (*max_closed < 0 || *max_closed > 1000000) {
                fail("incidents.max_closed_incidents", "must be in range 0..1000000");
            }
            incidents.max_closed_incidents = *max_closed;
        }
        if (auto interval = optional_int(obj, "cleanup_interval_seconds", prefix)) {
            if (*interval < 1 || *interval > 86400) {
                fail("incidents.cleanup_interval_seconds", "must be in range 1..86400");
            }
            incidents.cleanup_interval_seconds = *interval;
        }
    }

    void parse_flap(object& root, FlapConfig& flap)
    {
        value flap_value;
        auto error = root.find_field_unordered("flap").get(flap_value);
        if (error == simdjson::NO_SUCH_FIELD) {
            return;
        }
        if (error != simdjson::SUCCESS) {
            fail("flap", "invalid value: " + describe(error));
        }

        object obj;
        error = flap_value.get_object().get(obj);
        if (error != simdjson::SUCCESS) {
            fail("flap", "must be a JSON object");
        }

        std::string const prefix = "flap.";
        if (auto enabled = optional_bool(obj, "enabled", prefix)) {
            flap.enabled = *enabled;
        }
        if (auto window = optional_int(obj, "window_seconds", prefix)) {
            if (*window < 1 || *window > 86400) {
                fail("flap.window_seconds", "must be in range 1..86400");
            }
            flap.window_seconds = *window;
        }
        if (auto threshold = optional_int(obj, "start_threshold", prefix)) {
            if (*threshold < 2 || *threshold > 16) {
                fail("flap.start_threshold", "must be in range 2..16");
            }
            flap.start_threshold = *threshold;
        }
        if (auto stability = optional_int(obj, "stability_seconds", prefix)) {
            if (*stability < 1 || *stability > 86400) {
                fail("flap.stability_seconds", "must be in range 1..86400");
            }
            flap.stability_seconds = *stability;
        }
    }

    void validate_webhook_url(std::string const & url)
    {
        if (!std::regex_match(
                url, make_static_regex(R"(^(https?)://[A-Za-z0-9.-]+(:[0-9]{1,5})?(/[A-Za-z0-9/_.?&=%-]*)?$)"))) {
            fail(
                "alerts.webhook_url",
                "must be http(s)://host[:port][/path] with no whitespace, quotes, "
                "`*`, or unquoted shell metacharacters; `&`, `?`, `=` are allowed "
                "and safely quoted");
        }

        auto const scheme_end = url.find("://");
        auto const rest       = std::string_view(url).substr(scheme_end + 3);
        auto const authority  = rest.substr(0, rest.find('/'));
        auto const colon      = authority.find(':');
        if (colon != std::string_view::npos) {
            auto const port_text = authority.substr(colon + 1);
            int port             = 0;
            auto const result    = std::from_chars(port_text.data(), port_text.data() + port_text.size(), port);
            if (result.ec != std::errc() || result.ptr != port_text.data() + port_text.size() || port < 0 ||
                port > 65535) {
                fail("alerts.webhook_url", "port must be in range 0..65535");
            }
        }
    }

    void validate_smtp_url(std::string const & url)
    {
        if (!std::regex_match(url, make_static_regex(R"(^(smtps?)://[A-Za-z0-9.-]+(:[0-9]{1,5})?$)"))) {
            fail(
                "alerts.email.smtp_url",
                "must be smtp(s)://host[:port] with no path, whitespace or shell metacharacters");
        }

        auto const colon = url.find(':', url.find("://") + 3);
        if (colon != std::string::npos) {
            auto const port_text = std::string_view(url).substr(colon + 1);
            int port             = 0;
            auto const result    = std::from_chars(port_text.data(), port_text.data() + port_text.size(), port);
            if (result.ec != std::errc() || result.ptr != port_text.data() + port_text.size() || port < 0 ||
                port > 65535) {
                fail("alerts.email.smtp_url", "port must be in range 0..65535");
            }
        }
    }

    void validate_email_address(std::string const & address, std::string const & field)
    {
        if (!std::regex_match(address, make_static_regex(R"(^[A-Za-z0-9._%+-]+@[A-Za-z0-9.-]+$)"))) {
            fail(field, "must be an email address with no whitespace or control characters");
        }
    }

    void validate_credential(std::string const & value, std::string const & field)
    {
        if (value.find_first_of("\r\n\"\\") != std::string::npos) {
            fail(field, "must not contain CR, LF, quotes or backslashes");
        }
    }

    void parse_email(object& alerts_obj, EmailConfig& email, bool alerts_enabled)
    {
        value email_value;
        auto error = alerts_obj.find_field_unordered("email").get(email_value);
        if (error == simdjson::NO_SUCH_FIELD) {
            return;
        }
        if (error != simdjson::SUCCESS) {
            fail("alerts.email", "invalid value: " + describe(error));
        }

        object obj;
        error = email_value.get_object().get(obj);
        if (error != simdjson::SUCCESS) {
            fail("alerts.email", "must be a JSON object");
        }

        std::string const prefix = "alerts.email.";
        if (auto enabled = optional_bool(obj, "enabled", prefix)) {
            email.enabled = *enabled;
        }
        if (auto starttls = optional_bool(obj, "starttls", prefix)) {
            email.starttls = *starttls;
        }
        if (auto smtp_url = optional_string_or_empty(obj, "smtp_url", prefix)) {
            email.smtp_url = std::move(*smtp_url);
        }
        if (auto from = optional_string_or_empty(obj, "from", prefix)) {
            email.from = std::move(*from);
        }
        if (auto to = optional_string_or_empty(obj, "to", prefix)) {
            email.to = std::move(*to);
        }
        if (auto username = optional_string_or_empty(obj, "username", prefix)) {
            email.username = std::move(*username);
        }
        if (auto password = optional_string_or_empty(obj, "password", prefix)) {
            email.password = std::move(*password);
        }

        if (email.enabled && !alerts_enabled) {
            fail("alerts.email.enabled", "requires alerts.enabled");
        }
        if (!email.enabled) {
            return;
        }

        if (email.smtp_url.empty()) {
            fail("alerts.email.smtp_url", "must not be empty when email is enabled");
        }
        if (email.from.empty()) {
            fail("alerts.email.from", "must not be empty when email is enabled");
        }
        if (email.to.empty()) {
            fail("alerts.email.to", "must not be empty when email is enabled");
        }
        validate_smtp_url(email.smtp_url);
        validate_email_address(email.from, "alerts.email.from");
        validate_email_address(email.to, "alerts.email.to");

        bool const has_username = !email.username.empty();
        bool const has_password = !email.password.empty();
        if (has_username != has_password) {
            fail(
                has_username ? "alerts.email.password" : "alerts.email.username",
                "username and password must both be set or both be empty");
        }
        if (has_username) {
            validate_credential(email.username, "alerts.email.username");
            validate_credential(email.password, "alerts.email.password");
        }
    }

    void parse_alerts(object& root, AlertConfig& alerts)
    {
        value alerts_value;
        auto error = root.find_field_unordered("alerts").get(alerts_value);
        if (error == simdjson::NO_SUCH_FIELD) {
            return;
        }
        if (error != simdjson::SUCCESS) {
            fail("alerts", "invalid value: " + describe(error));
        }

        object obj;
        error = alerts_value.get_object().get(obj);
        if (error != simdjson::SUCCESS) {
            fail("alerts", "must be a JSON object");
        }

        std::string const prefix = "alerts.";
        if (auto enabled = optional_bool(obj, "enabled", prefix)) {
            alerts.enabled = *enabled;
        }
        if (auto url = optional_string_or_empty(obj, "webhook_url", prefix)) {
            alerts.webhook_url = std::move(*url);
        }
        if (auto on_down = optional_bool(obj, "on_down", prefix)) {
            alerts.on_down = *on_down;
        }
        if (auto on_recovery = optional_bool(obj, "on_recovery", prefix)) {
            alerts.on_recovery = *on_recovery;
        }
        if (auto on_maintenance = optional_bool(obj, "on_maintenance", prefix)) {
            alerts.on_maintenance = *on_maintenance;
        }
        if (auto timeout = optional_int(obj, "timeout_seconds", prefix)) {
            if (*timeout < 1 || *timeout > 300) {
                fail("alerts.timeout_seconds", "must be in range 1..300");
            }
            alerts.timeout_seconds = *timeout;
        }
        if (auto retries = optional_int(obj, "max_retries", prefix)) {
            if (*retries < 0 || *retries > 5) {
                fail("alerts.max_retries", "must be in range 0..5");
            }
            alerts.max_retries = *retries;
        }
        parse_email(obj, alerts.email, alerts.enabled);

        if (!alerts.webhook_url.empty()) {
            validate_webhook_url(alerts.webhook_url);
        }
        if (alerts.enabled && alerts.webhook_url.empty() && !alerts.email.enabled) {
            fail("alerts.webhook_url", "must not be empty when alerts are enabled without an email channel");
        }
        if (!alerts.enabled && !alerts.webhook_url.empty()) {
            fail("alerts.webhook_url", "must be empty when alerts are disabled");
        }
    }

    // True if anything occupies `p` itself, including a dangling symlink.
    // (std::filesystem::exists follows symlinks; a missing link target must
    // not decide whether the link itself is there.)
    bool path_lexists(std::filesystem::path const & p)
    {
        std::error_code ec;
        return std::filesystem::exists(std::filesystem::symlink_status(p, ec));
    }

} // namespace

Config load_config(std::filesystem::path const & path)
{
    std::ifstream input(path, std::ios::binary);
    if (!input) {
        fail("config file", "cannot open " + path.string());
    }
    std::string const text((std::istreambuf_iterator<char>(input)), std::istreambuf_iterator<char>());
    if (input.bad()) {
        fail("config file", "cannot read " + path.string());
    }

    simdjson::ondemand::parser parser;
    simdjson::padded_string const padded(text);
    simdjson::ondemand::document document;
    auto error = parser.iterate(padded).get(document);
    if (error != simdjson::SUCCESS) {
        fail("config", "malformed JSON: " + describe(error));
    }

    object root;
    error = document.get_object().get(root);
    if (error != simdjson::SUCCESS) {
        fail("config", "top level must be a JSON object: " + describe(error));
    }

    Config config;
    if (auto data_dir = optional_string(root, "data_dir")) {
        if (data_dir->empty()) {
            fail("data_dir", "must not be empty");
        }
        config.data_dir = std::move(*data_dir);
    }
    config.worker_threads   = positive_or(optional_int(root, "worker_threads"), 2, "worker_threads");
    config.default_interval = positive_or(optional_int(root, "default_interval"), 60, "default_interval");
    if (auto path_value = optional_string(root, "status_json_path")) {
        if (path_value->empty()) {
            fail("status_json_path", "must not be empty");
        }
        config.status_json_path = std::move(*path_value);
    }
    if (auto path_value = optional_string(root, "status_html_path")) {
        if (path_value->empty()) {
            fail("status_html_path", "must not be empty");
        }
        config.status_html_path = std::move(*path_value);
    }
    if (auto cycles = optional_int(root, "max_cycles")) {
        if (*cycles <= 0) {
            fail("max_cycles", "must be positive");
        }
        config.max_cycles = *cycles;
    }
    parse_web(root, config.web);
    parse_auth(root, config.auth);
    parse_alerts(root, config.alerts);
    parse_flap(root, config.flap);
    parse_incidents(root, config.incidents);
    parse_history(root, config.history);

    value services_value;
    error = root.find_field_unordered("services").get(services_value);
    if (error == simdjson::NO_SUCH_FIELD) {
        fail("services", "missing required field");
    }
    if (error != simdjson::SUCCESS) {
        fail("services", "invalid value: " + describe(error));
    }
    array services;
    error = services_value.get(services);
    if (error != simdjson::SUCCESS) {
        fail("services", "must be an array");
    }

    for (auto item : services) {
        object service_object;
        error = item.get_object().get(service_object);
        if (error != simdjson::SUCCESS) {
            fail("services", "each service must be a JSON object");
        }
        auto service = std::make_shared<Service>();
        parse_service(service_object, *service, config.default_interval);
        config.services.push_back(std::move(service));
    }
    return config;
}

bool ensure_config_exists(std::filesystem::path const & path)
{
    // Never touch an existing path (file, directory, symlink, ...).
    if (path_lexists(path)) {
        return false;
    }

    // Minimal valid config: `services` is required but an empty array is
    // accepted; every other field has a safe default. No secrets.
    static constexpr std::string_view kSkeleton = "{\"services\": []}\n";

    // Exclusive create: do not clobber a file created concurrently. RAII closes.
    struct FileCloser
    {
            void operator()(std::FILE* f) const noexcept
            {
                if (f != nullptr) {
                    (void)pinghq_fclose(f);
                }
            }
    };
    using FilePtr = std::unique_ptr<std::FILE, FileCloser>;
#ifdef _WIN32
    FilePtr raw(_wfopen(path.wstring().c_str(), L"wxb"));
#else
    FilePtr raw(std::fopen(path.c_str(), "wx"));
#endif
    if (raw == nullptr) {
        // Lost a create race: something now occupies the path; don't clobber.
        if (path_lexists(path)) {
            return false;
        }
        fail("config file", "cannot create " + path.string());
    }

    bool ok = std::fwrite(kSkeleton.data(), 1, kSkeleton.size(), raw.get()) == kSkeleton.size();
    if (ok) {
        ok = std::fflush(raw.get()) == 0;
    }
    if (pinghq_fclose(raw.release()) != 0) {
        ok = false;
    }
    if (!ok) {
        // We created this file exclusively; remove our partial artifact.
        std::error_code ec3;
        std::filesystem::remove(path, ec3);
        fail("config file", "cannot create " + path.string());
    }
    return true;
}

namespace
{

    // JSON escaping helper (same as StatusRenderer::json_escape)
    std::string json_escape(std::string_view text)
    {
        std::string out;
        out.reserve(text.size());
        for (char const ch : text) {
            auto const c = static_cast<unsigned char>(ch);
            switch (c) {
            case '"':
                out += "\\\"";
                break;
            case '\\':
                out += "\\\\";
                break;
            case '\b':
                out += "\\b";
                break;
            case '\f':
                out += "\\f";
                break;
            case '\n':
                out += "\\n";
                break;
            case '\r':
                out += "\\r";
                break;
            case '\t':
                out += "\\t";
                break;
            default:
                if (c < 0x20) {
                    out += fmt::format("\\u{:04x}", static_cast<unsigned int>(c));
                } else {
                    out.push_back(static_cast<char>(c));
                }
                break;
            }
        }
        return out;
    }

    std::string_view type_name(CheckType type)
    {
        switch (type) {
        case CheckType::Http:
            return "http";
        case CheckType::Tcp:
            return "tcp";
        case CheckType::Icmp:
            return "icmp";
        case CheckType::Custom:
            return "custom";
        }
        return "http";
    }

    std::string to_json_field(std::string_view key, std::string_view value, bool redact)
    {
        if (redact) {
            return "\"" + std::string(key) + R"(": "***REDACTED***")";
        }
        return "\"" + std::string(key) + "\": \"" + json_escape(value) + "\"";
    }

    std::string to_json_field(std::string_view key, int value)
    {
        return "\"" + std::string(key) + "\": " + std::to_string(value);
    }

    std::string to_json_field(std::string_view key, bool value)
    {
        return "\"" + std::string(key) + "\": " + (value ? "true" : "false");
    }

} // namespace

std::string to_json(Config const & config, bool redact_secrets)
{
    std::ostringstream out;
    out << "{";

    // data_dir
    out << "\n  " << to_json_field("data_dir", config.data_dir, false);

    // web
    out << ",\n  \"web\": {";
    out << "\n    " << to_json_field("enabled", config.web.enabled);
    out << ",\n    " << to_json_field("bind", config.web.bind, false);
    out << ",\n    " << to_json_field("port", config.web.port);
    if (!config.web.static_dir.empty()) {
        out << ",\n    " << to_json_field("static_dir", config.web.static_dir, false);
    }
    out << ",\n    " << to_json_field("refresh_seconds", config.web.refresh_seconds);
    out << ",\n    " << to_json_field("secure_cookies", config.web.secure_cookies);
    if (!config.web.allowed_origin.empty()) {
        out << ",\n    " << to_json_field("allowed_origin", config.web.allowed_origin, false);
    }
    out << "\n  }";

    // auth (OIDC provider settings must survive config UI writes)
    out << ",\n  \"auth\": {";
    out << "\n    \"oidc_providers\": [";
    for (std::size_t i = 0; i < config.auth.oidc_providers.size(); ++i) {
        auto const & provider = config.auth.oidc_providers.at(i);
        out << (i == 0 ? "" : ",") << "\n      {" << to_json_field("name", provider.name, false) << ", "
            << to_json_field("issuer", provider.issuer, false) << ", "
            << to_json_field("client_id", provider.client_id, false) << ", "
            << to_json_field("client_secret", provider.client_secret, redact_secrets) << ", \"scopes\": [";
        for (std::size_t j = 0; j < provider.scopes.size(); ++j) {
            out << (j == 0 ? "" : ", ") << "\"" << json_escape(provider.scopes.at(j)) << "\"";
        }
        out << "]"
            << ", " << to_json_field("button_text", provider.button_text, false) << ", "
            << to_json_field("button_color", provider.button_color, false) << "}";
    }
    out << "\n    ]";
    if (config.auth.github_provider) {
        out << ",\n    \"github_provider\": {"
            << to_json_field("client_id", config.auth.github_provider->client_id, false) << ", "
            << to_json_field("client_secret", config.auth.github_provider->client_secret, redact_secrets) << "}";
    }
    out << ",\n    " << to_json_field("external_base_url", config.auth.external_base_url, false)
        << ",\n    \"trusted_proxies\": [";
    for (std::size_t i = 0; i < config.auth.trusted_proxies.size(); ++i) {
        out << (i == 0 ? "" : ", ") << "\"" << json_escape(config.auth.trusted_proxies.at(i)) << "\"";
    }
    out << "]\n  }";

    // alerts
    out << ",\n  \"alerts\": {";
    out << "\n    " << to_json_field("enabled", config.alerts.enabled);
    if (config.alerts.webhook_url.empty()) {
        out << ",\n    " << to_json_field("webhook_url", config.alerts.webhook_url, redact_secrets);
    } else {
        out << ",\n    " << to_json_field("webhook_url", config.alerts.webhook_url, redact_secrets);
    }
    out << ",\n    " << to_json_field("on_down", config.alerts.on_down);
    out << ",\n    " << to_json_field("on_recovery", config.alerts.on_recovery);
    out << ",\n    " << to_json_field("on_maintenance", config.alerts.on_maintenance);
    out << ",\n    " << to_json_field("timeout_seconds", config.alerts.timeout_seconds);
    out << ",\n    " << to_json_field("max_retries", config.alerts.max_retries);
    out << ",\n    \"email\": {";
    out << "\n      " << to_json_field("enabled", config.alerts.email.enabled);
    out << ",\n      " << to_json_field("starttls", config.alerts.email.starttls);
    if (!config.alerts.email.smtp_url.empty()) {
        out << ",\n      " << to_json_field("smtp_url", config.alerts.email.smtp_url, redact_secrets);
    }
    if (!config.alerts.email.from.empty()) {
        out << ",\n      " << to_json_field("from", config.alerts.email.from, false);
    }
    if (!config.alerts.email.to.empty()) {
        out << ",\n      " << to_json_field("to", config.alerts.email.to, false);
    }
    if (!config.alerts.email.username.empty()) {
        out << ",\n      " << to_json_field("username", config.alerts.email.username, redact_secrets);
    }
    if (!config.alerts.email.password.empty()) {
        out << ",\n      " << to_json_field("password", config.alerts.email.password, redact_secrets);
    }
    out << "\n    }";
    out << "\n  }";

    // flap
    out << ",\n  \"flap\": {";
    out << "\n    " << to_json_field("enabled", config.flap.enabled);
    out << ",\n    " << to_json_field("window_seconds", config.flap.window_seconds);
    out << ",\n    " << to_json_field("start_threshold", config.flap.start_threshold);
    out << ",\n    " << to_json_field("stability_seconds", config.flap.stability_seconds);
    out << "\n  }";

    // history
    out << ",\n  \"history\": {";
    out << "\n    " << to_json_field("check_history_retention_days", config.history.check_history_retention_days);
    out << ",\n    " << to_json_field("max_check_results", config.history.max_check_results);
    out << ",\n    " << to_json_field("cleanup_interval_seconds", config.history.cleanup_interval_seconds);
    out << "\n  }";

    // incidents
    out << ",\n  \"incidents\": {";
    out << "\n    " << to_json_field("incident_retention_days", config.incidents.incident_retention_days);
    out << ",\n    " << to_json_field("max_closed_incidents", config.incidents.max_closed_incidents);
    out << ",\n    " << to_json_field("cleanup_interval_seconds", config.incidents.cleanup_interval_seconds);
    out << "\n  }";

    // worker_threads, default_interval, status_json_path, status_html_path, max_cycles
    out << ",\n  " << to_json_field("worker_threads", config.worker_threads);
    out << ",\n  " << to_json_field("default_interval", config.default_interval);
    out << ",\n  " << to_json_field("status_json_path", config.status_json_path, false);
    out << ",\n  " << to_json_field("status_html_path", config.status_html_path, false);
    if (config.max_cycles.has_value()) {
        out << ",\n  " << to_json_field("max_cycles", *config.max_cycles);
    }

    // services
    out << ",\n  \"services\": [";
    bool first_service = true;
    for (auto const & svc : config.services) {
        if (!first_service) {
            out << ",";
        }
        first_service = false;
        out << "\n    {";
        out << "\n      " << to_json_field("id", svc->id, false);
        out << ",\n      " << to_json_field("name", svc->name, false);
        out << ",\n      " << to_json_field("type", type_name(svc->type), false);
        out << ",\n      " << to_json_field("target", svc->target, false);
        if (svc->method != "GET") {
            out << ",\n      " << to_json_field("method", svc->method, false);
        }
        if (svc->port != -1) {
            out << ",\n      " << to_json_field("port", svc->port);
        }
        out << ",\n      " << to_json_field("interval", svc->interval);
        out << ",\n      " << to_json_field("timeout", svc->timeout);
        out << ",\n      " << to_json_field("failure_threshold", svc->failure_threshold);
        if (!svc->expected_status_codes.empty()) {
            out << ",\n      \"expected_status_codes\": [";
            bool first_code = true;
            for (auto code : svc->expected_status_codes) {
                if (!first_code) {
                    out << ", ";
                }
                first_code = false;
                out << code;
            }
            out << "]";
        }
        if (!svc->tags.empty()) {
            out << ",\n      \"tags\": [";
            bool first_tag = true;
            for (auto const & tag : svc->tags) {
                if (!first_tag) {
                    out << ", ";
                }
                first_tag = false;
                out << "\"" << json_escape(tag) << "\"";
            }
            out << "]";
        }
        if (svc->maintenance) {
            out << ",\n      " << to_json_field("maintenance", svc->maintenance);
        }
        out << "\n    }";
    }
    out << "\n  ]";

    out << "\n}";
    return out.str();
}

namespace
{

    // Helper to parse form values
    std::string form_value(std::map<std::string, std::string> const & form, std::string_view key)
    {
        auto const it = form.find(std::string(key));
        return it == form.end() ? std::string{} : it->second;
    }

    std::optional<int> form_int(std::map<std::string, std::string> const & form, std::string_view key)
    {
        auto const it = form.find(std::string(key));
        if (it == form.end() || it->second.empty()) {
            return std::nullopt;
        }
        int value                   = 0;
        std::string_view const text = it->second;
        auto const [ptr, ec]        = std::from_chars(text.data(), text.data() + text.size(), value);
        if (ec != std::errc{} || ptr != text.data() + text.size()) {
            return std::nullopt;
        }
        return value;
    }

    // Validation helpers
    bool is_valid_http_url(std::string const & url)
    {
        if (!std::regex_match(
                url, make_static_regex(R"(^(https?)://[A-Za-z0-9.-]+(:[0-9]{1,5})?(/[A-Za-z0-9/_.?&=%-]*)?$)"))) {
            return false;
        }
        auto const scheme_end = url.find("://");
        auto const rest       = std::string_view(url).substr(scheme_end + 3);
        auto const authority  = rest.substr(0, rest.find('/'));
        auto const colon      = authority.find(':');
        if (colon != std::string_view::npos) {
            auto const port_text = authority.substr(colon + 1);
            int port             = 0;
            auto const result    = std::from_chars(port_text.data(), port_text.data() + port_text.size(), port);
            if (result.ec != std::errc{} || result.ptr != port_text.data() + port_text.size() || port < 0 ||
                port > 65535) {
                return false;
            }
        }
        return true;
    }

    bool is_valid_tcp_target(std::string const & target)
    {
        // host:port format
        auto const colon = target.rfind(':');
        if (colon == std::string::npos || colon == 0 || colon == target.size() - 1) {
            return false;
        }
        std::string const host          = target.substr(0, colon);
        std::string_view const port_str = std::string_view(target).substr(colon + 1);
        if (host.empty()) {
            return false;
        }
        int port          = 0;
        auto const result = std::from_chars(port_str.data(), port_str.data() + port_str.size(), port);
        return result.ec == std::errc{} && result.ptr == port_str.data() + port_str.size() && port > 0 && port <= 65535;
    }

    bool is_valid_icmp_target(std::string const & target)
    {
        // IPv4 or IPv6 address or hostname
        // Simple check: non-empty, no spaces
        if (target.empty() || target.find(' ') != std::string::npos) {
            return false;
        }
        // Basic IPv4 pattern
        static std::regex const & ipv4_pattern = make_static_regex(R"(^(\d{1,3}\.){3}\d{1,3}$)");
        // Basic hostname pattern
        static std::regex const & hostname_pattern = make_static_regex(R"(^[A-Za-z0-9.-]+$)");
        return std::regex_match(target, ipv4_pattern) || std::regex_match(target, hostname_pattern);
    }

    bool is_valid_email_address(std::string const & address)
    {
        return std::regex_match(address, make_static_regex(R"(^[A-Za-z0-9._%+-]+@[A-Za-z0-9.-]+$)"));
    }

    bool is_valid_smtp_url(std::string const & url)
    {
        if (!std::regex_match(url, make_static_regex(R"(^(smtps?)://[A-Za-z0-9.-]+(:[0-9]{1,5})?$)"))) {
            return false;
        }
        auto const colon = url.find(':', url.find("://") + 3);
        if (colon != std::string::npos) {
            auto const port_text = std::string_view(url).substr(colon + 1);
            int port             = 0;
            auto const result    = std::from_chars(port_text.data(), port_text.data() + port_text.size(), port);
            if (result.ec != std::errc{} || result.ptr != port_text.data() + port_text.size() || port < 0 ||
                port > 65535) {
                return false;
            }
        }
        return true;
    }

    bool has_forbidden_chars(std::string const & value)
    {
        return value.find_first_of("\r\n\"\\") != std::string::npos;
    }

} // namespace

ConfigValidation validate_from_form(std::map<std::string, std::string> const & form)
{
    ConfigValidation result;
    result.ok = false;

    // Helper to check if a section is present in the form
    // Service forms must have at least one of: id, name, type, target (core service identifiers)
    // interval_seconds and timeout_seconds alone are not enough as they appear in other sections
    auto has_service_fields = [&]() {
        return form.contains("id") || form.contains("name") || form.contains("type") || form.contains("target");
    };

    auto has_alerts_fields = [&]() {
        // Must have at least one alerts-specific field beyond just "enabled"
        bool const has_enabled = form.contains("enabled");
        bool const has_specific =
            form.contains("webhook_url") || form.contains("on_down") || form.contains("on_recovery") ||
            form.contains("on_maintenance") || form.contains("timeout_seconds") || form.contains("max_retries") ||
            form.contains("email.enabled") || form.contains("email.smtp_url") || form.contains("email.from") ||
            form.contains("email.to") || form.contains("email.username") || form.contains("email.password") ||
            form.contains("email.starttls");
        return has_enabled && has_specific;
    };

    auto has_web_fields = [&]() {
        // Only detect web section if it has web-specific fields (not just generic "enabled")
        return form.contains("web.enabled") || form.contains("web.bind") || form.contains("web.port") ||
               form.contains("web.static_dir") || form.contains("web.refresh_seconds") ||
               form.contains("web.secure_cookies") || form.contains("web.allowed_origin") || form.contains("bind") ||
               form.contains("port") || form.contains("static_dir") || form.contains("refresh_seconds") ||
               form.contains("secure_cookies") || form.contains("allowed_origin");
    };

    auto has_flap_fields = [&]() {
        // Check for flap-specific unique fields (not generic "enabled")
        return form.contains("flap.window_seconds") || form.contains("flap.start_threshold") ||
               form.contains("flap.stability_seconds") || form.contains("window_seconds") ||
               form.contains("start_threshold") || form.contains("stability_seconds");
    };

    auto has_history_fields = [&]() {
        return form.contains("history.check_history_retention_days") || form.contains("history.max_check_results") ||
               form.contains("history.cleanup_interval_seconds") || form.contains("check_history_retention_days") ||
               form.contains("max_check_results") || form.contains("cleanup_interval_seconds");
    };

    auto has_incidents_fields = [&]() {
        return form.contains("incidents.incident_retention_days") || form.contains("incidents.max_closed_incidents") ||
               form.contains("incidents.cleanup_interval_seconds");
    };

    // If it looks like a service form, validate as service
    if (has_service_fields()) {
        std::string const id     = form_value(form, "id");
        std::string const name   = form_value(form, "name");
        std::string const type   = form_value(form, "type");
        std::string const target = form_value(form, "target");
        auto interval            = form_int(form, "interval_seconds");
        auto timeout             = form_int(form, "timeout_seconds");

        if (id.empty()) {
            result.error_field   = "id";
            result.error_message = "Service ID is required";
            return result;
        }
        if (name.empty()) {
            result.error_field   = "name";
            result.error_message = "Service name is required";
            return result;
        }
        if (type != "http" && type != "tcp" && type != "icmp" && type != "custom") {
            result.error_field   = "type";
            result.error_message = "Type must be http, tcp, icmp, or custom";
            return result;
        }
        if (target.empty()) {
            result.error_field   = "target";
            result.error_message = "Target is required";
            return result;
        }

        // Validate target based on type
        if (type == "http" && !is_valid_http_url(target)) {
            result.error_field   = "target";
            result.error_message = "Invalid HTTP URL";
            return result;
        }
        if (type == "tcp" && !is_valid_tcp_target(target)) {
            result.error_field   = "target";
            result.error_message = "Invalid TCP target (must be host:port)";
            return result;
        }
        if (type == "icmp" && !is_valid_icmp_target(target)) {
            result.error_field   = "target";
            result.error_message = "Invalid ICMP target (must be IP or hostname)";
            return result;
        }
        if (type == "custom" && target.empty()) {
            result.error_field   = "target";
            result.error_message = "Custom command is required";
            return result;
        }

        if (!interval.has_value() || *interval <= 0) {
            result.error_field   = "interval_seconds";
            result.error_message = "Interval must be a positive integer";
            return result;
        }
        if (!timeout.has_value() || *timeout <= 0) {
            result.error_field   = "timeout_seconds";
            result.error_message = "Timeout must be a positive integer";
            return result;
        }

        result.ok = true;
        return result;
    }

    // Validate alerts section if present
    if (has_alerts_fields()) {
        bool const alerts_enabled = form_value(form, "enabled") == "on" || form_value(form, "enabled") == "true";

        if (alerts_enabled) {
            std::string const webhook_url = form_value(form, "webhook_url");
            if (webhook_url.empty()) {
                // Check if email is enabled as alternative
                bool const email_enabled =
                    form_value(form, "email.enabled") == "on" || form_value(form, "email.enabled") == "true";
                if (!email_enabled) {
                    result.error_field   = "webhook_url";
                    result.error_message = "Webhook URL is required when alerts are enabled without email";
                    return result;
                }
            } else if (!is_valid_http_url(webhook_url)) {
                result.error_field   = "webhook_url";
                result.error_message = "Invalid webhook URL";
                return result;
            }

            auto alert_timeout = form_int(form, "timeout_seconds");
            if (alert_timeout.has_value() && (*alert_timeout < 1 || *alert_timeout > 300)) {
                result.error_field   = "timeout_seconds";
                result.error_message = "Alert timeout must be in range 1..300";
                return result;
            }

            auto max_retries = form_int(form, "max_retries");
            if (max_retries.has_value() && (*max_retries < 0 || *max_retries > 5)) {
                result.error_field   = "max_retries";
                result.error_message = "Max retries must be in range 0..5";
                return result;
            }

            // Validate email subsection if enabled
            bool const email_enabled =
                form_value(form, "email.enabled") == "on" || form_value(form, "email.enabled") == "true";
            if (email_enabled) {
                std::string const smtp_url = form_value(form, "email.smtp_url");
                if (smtp_url.empty()) {
                    result.error_field   = "email.smtp_url";
                    result.error_message = "SMTP URL is required when email is enabled";
                    return result;
                }
                if (!is_valid_smtp_url(smtp_url)) {
                    result.error_field   = "email.smtp_url";
                    result.error_message = "Invalid SMTP URL";
                    return result;
                }

                std::string const from = form_value(form, "email.from");
                if (from.empty() || !is_valid_email_address(from)) {
                    result.error_field   = "email.from";
                    result.error_message = "Valid from email address is required";
                    return result;
                }

                std::string const to = form_value(form, "email.to");
                if (to.empty() || !is_valid_email_address(to)) {
                    result.error_field   = "email.to";
                    result.error_message = "Valid to email address is required";
                    return result;
                }

                std::string const username = form_value(form, "email.username");
                std::string const password = form_value(form, "email.password");
                bool const has_username    = !username.empty();
                bool const has_password    = !password.empty();
                // Allow blank password when username is provided (means "keep current password from config")
                // The form handler will merge with existing config and preserve password if blank
                if (has_username && has_password) {
                    // Both provided - validate both
                } else if (!has_username && !has_password) {
                    // Both empty - OK
                } else if (has_username && !has_password) {
                    // Username provided, password blank = keep current (OK)
                } else {
                    // Username empty but password provided = invalid
                    result.error_field   = "email.username";
                    result.error_message = "Username is required when password is provided";
                    return result;
                }
                if (has_username && has_password) {
                    if (has_forbidden_chars(username) || has_forbidden_chars(password)) {
                        result.error_field   = has_forbidden_chars(username) ? "email.username" : "email.password";
                        result.error_message = "Credentials must not contain CR, LF, quotes or backslashes";
                        return result;
                    }
                }
            }
        }
        result.ok = true;
        return result;
    }

    // Validate web section if present
    if (has_web_fields()) {
        // Accept both prefixed (web.bind) and non-prefixed (bind) field names
        std::string bind = form_value(form, "web.bind");
        if (bind.empty()) {
            bind = form_value(form, "bind");
        }
        if (bind.empty()) {
            result.error_field   = "bind";
            result.error_message = "Bind address is required";
            return result;
        }
        auto port = form_int(form, "web.port");
        if (!port.has_value()) {
            port = form_int(form, "port");
        }
        if (port.has_value() && (*port < 0 || *port > 65535)) {
            result.error_field   = "port";
            result.error_message = "Port must be in range 0..65535";
            return result;
        }
        auto refresh = form_int(form, "web.refresh_seconds");
        if (!refresh.has_value()) {
            refresh = form_int(form, "refresh_seconds");
        }
        if (refresh.has_value() && *refresh < 0) {
            result.error_field   = "refresh_seconds";
            result.error_message = "Refresh seconds must not be negative";
            return result;
        }
        std::string static_dir = form_value(form, "web.static_dir");
        if (static_dir.empty()) {
            static_dir = form_value(form, "static_dir");
        }
        if (!static_dir.empty()) {
            std::error_code ec;
            if (!std::filesystem::is_directory(static_dir, ec)) {
                result.error_field   = "static_dir";
                result.error_message = "Directory does not exist";
                return result;
            }
        }
        std::string allowed_origin = form_value(form, "web.allowed_origin");
        if (allowed_origin.empty()) {
            allowed_origin = form_value(form, "allowed_origin");
        }
        if (!allowed_origin.empty()) {
            if (!std::regex_match(allowed_origin, make_static_regex(R"(^(https?)://[A-Za-z0-9.-]+(:[0-9]{1,5})?$)"))) {
                result.error_field   = "allowed_origin";
                result.error_message = "Must be http(s)://host[:port] with no path";
                return result;
            }
        }
        result.ok = true;
        return result;
    }

    // Validate flap section if present
    if (has_flap_fields()) {
        // Check both prefixed and non-prefixed field names
        auto flap_window = form_int(form, "flap.window_seconds");
        if (!flap_window.has_value()) {
            flap_window = form_int(form, "window_seconds");
        }
        if (flap_window.has_value() && (*flap_window < 1 || *flap_window > 86400)) {
            result.error_field   = "window_seconds";
            result.error_message = "Flap window must be in range 1..86400";
            return result;
        }
        auto flap_threshold = form_int(form, "flap.start_threshold");
        if (!flap_threshold.has_value()) {
            flap_threshold = form_int(form, "start_threshold");
        }
        if (flap_threshold.has_value() && (*flap_threshold < 2 || *flap_threshold > 16)) {
            result.error_field   = "start_threshold";
            result.error_message = "Flap start threshold must be in range 2..16";
            return result;
        }
        auto flap_stability = form_int(form, "flap.stability_seconds");
        if (!flap_stability.has_value()) {
            flap_stability = form_int(form, "stability_seconds");
        }
        if (flap_stability.has_value() && (*flap_stability < 1 || *flap_stability > 86400)) {
            result.error_field   = "stability_seconds";
            result.error_message = "Flap stability must be in range 1..86400";
            return result;
        }
        result.ok = true;
        return result;
    }

    // Validate history section if present
    if (has_history_fields()) {
        // Check both prefixed and non-prefixed field names
        auto history_retention = form_int(form, "history.check_history_retention_days");
        if (!history_retention.has_value()) {
            history_retention = form_int(form, "check_history_retention_days");
        }
        if (history_retention.has_value() && (*history_retention < 0 || *history_retention > 36500)) {
            result.error_field   = "check_history_retention_days";
            result.error_message = "Retention days must be in range 0..36500";
            return result;
        }
        auto history_max = form_int(form, "history.max_check_results");
        if (!history_max.has_value()) {
            history_max = form_int(form, "max_check_results");
        }
        if (history_max.has_value() && (*history_max < 0 || *history_max > 100000000)) {
            result.error_field   = "max_check_results";
            result.error_message = "Max check results must be in range 0..100000000";
            return result;
        }
        auto history_cleanup = form_int(form, "history.cleanup_interval_seconds");
        if (!history_cleanup.has_value()) {
            history_cleanup = form_int(form, "cleanup_interval_seconds");
        }
        if (history_cleanup.has_value() && (*history_cleanup < 1 || *history_cleanup > 86400)) {
            result.error_field   = "cleanup_interval_seconds";
            result.error_message = "Cleanup interval must be in range 1..86400";
            return result;
        }
        result.ok = true;
        return result;
    }

    // Validate incidents section if present
    if (has_incidents_fields()) {
        auto incidents_retention = form_int(form, "incidents.incident_retention_days");
        if (incidents_retention.has_value() && (*incidents_retention < 0 || *incidents_retention > 36500)) {
            result.error_field   = "incidents.incident_retention_days";
            result.error_message = "Incident retention days must be in range 0..36500";
            return result;
        }
        auto incidents_max = form_int(form, "incidents.max_closed_incidents");
        if (incidents_max.has_value() && (*incidents_max < 0 || *incidents_max > 1000000)) {
            result.error_field   = "incidents.max_closed_incidents";
            result.error_message = "Max closed incidents must be in range 0..1000000";
            return result;
        }
        auto incidents_cleanup = form_int(form, "incidents.cleanup_interval_seconds");
        if (incidents_cleanup.has_value() && (*incidents_cleanup < 1 || *incidents_cleanup > 86400)) {
            result.error_field   = "incidents.cleanup_interval_seconds";
            result.error_message = "Incident cleanup interval must be in range 1..86400";
            return result;
        }
        result.ok = true;
        return result;
    }

    // Validate worker_threads if present (standalone)
    if (form.contains("worker_threads")) {
        auto worker_threads = form_int(form, "worker_threads");
        if (worker_threads.has_value() && *worker_threads <= 0) {
            result.error_field   = "worker_threads";
            result.error_message = "Worker threads must be positive";
            return result;
        }
        result.ok = true;
        return result;
    }

    // Validate default_interval if present (standalone)
    if (form.contains("default_interval")) {
        auto default_interval = form_int(form, "default_interval");
        if (default_interval.has_value() && *default_interval <= 0) {
            result.error_field   = "default_interval";
            result.error_message = "Default interval must be positive";
            return result;
        }
        result.ok = true;
        return result;
    }

    // No recognized section
    result.error_field   = "form";
    result.error_message = "No recognized configuration section in form";
    return result;
}
