// Copyright 2026 Jens A. Koch.
// SPDX-License-Identifier: MIT
// This file is part of jakoch/pinghq.

#pragma once

#include <filesystem>
#include <map>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

#include "core/config/Service.h"

struct WebConfig
{
        bool enabled     = false;
        std::string bind = "127.0.0.1";
        int port         = 8080;
        std::string static_dir;
        int refresh_seconds = 0;
        bool secure_cookies = false;
        std::string allowed_origin;
};

struct EmailConfig
{
        bool enabled  = false;
        bool starttls = false;
        std::string smtp_url, from, to, username, password;
};

struct AlertConfig
{
        bool enabled = false;
        std::string webhook_url;
        EmailConfig email;
        bool on_down        = true;
        bool on_recovery    = true;
        bool on_maintenance = false;
        int timeout_seconds = 10;
        int max_retries     = 2;
};

struct FlapConfig
{
        bool enabled          = true;
        int window_seconds    = 900;
        int start_threshold   = 3;
        int stability_seconds = 600;
};

struct HistoryConfig
{
        int check_history_retention_days = 90;     // 0..36500; 0 disables
        int max_check_results            = 100000; // per service; 0 disables
        int cleanup_interval_seconds     = 3600;   // 1..86400
};

struct IncidentRetention
{
        int incident_retention_days  = 90;   // 0..36500; 0 disables age purge
        int max_closed_incidents     = 1000; // 0..1000000; 0 disables cap
        int cleanup_interval_seconds = 3600; // 1..86400
};

struct OidcProvider
{
        std::string name;
        std::string issuer;
        std::string client_id;
        std::string client_secret;
        std::vector<std::string> scopes;
        std::string button_text;
        std::string button_color;
};

struct GithubProvider
{
        std::string client_id;
        std::string client_secret;
};

struct AuthConfig
{
        std::vector<OidcProvider> oidc_providers;
        std::optional<GithubProvider> github_provider;
        std::string external_base_url;
        std::vector<std::string> trusted_proxies;
};

struct Config
{
        std::string data_dir = "./data";
        WebConfig web;
        AuthConfig auth;
        AlertConfig alerts;
        FlapConfig flap;
        IncidentRetention incidents;
        HistoryConfig history;
        std::vector<std::shared_ptr<Service>> services;
        int worker_threads            = 2;
        int default_interval          = 60;
        std::string status_json_path  = "status.json";
        std::string status_html_path  = "status.html";
        std::optional<int> max_cycles = std::nullopt;
};

class ConfigError : public std::runtime_error
{
    public:
        using std::runtime_error::runtime_error;
};

Config load_config(std::filesystem::path const & path);

// Creates a minimal valid config file at `path` if nothing exists there.
// Returns true if a file was created; false if `path` already exists.
// Never overwrites an existing file and never creates parent directories.
// Throws ConfigError if creation is attempted and fails.
bool ensure_config_exists(std::filesystem::path const & path);

struct ConfigValidation
{
        bool ok = false;
        std::string error_field;
        std::string error_message;
};

std::string to_json(Config const & config, bool redact_secrets = true);
ConfigValidation validate_from_form(std::map<std::string, std::string> const & form);
