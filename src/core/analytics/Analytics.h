// Copyright 2026 Jens A. Koch.
// SPDX-License-Identifier: MIT
// This file is part of jakoch/pinghq.

#pragma once

#include <cstdint>
#include <ctime>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

class SqliteDb;

// Inclusive UTC ISO-8601 window shared by the incident and check-history
// sources (fixed 20-char timestamps, so string order is time order).
struct AnalyticsWindow
{
        std::string from;
        std::string to;
};

struct ServiceAnalytics
{
        std::string service_id;
        std::string name;
        int incidents_open            = 0;
        int incidents_closed          = 0;
        std::int64_t downtime_seconds = 0;
        std::optional<std::int64_t> mttr_seconds;
        std::int64_t longest_incident_seconds = 0;
        std::optional<std::int64_t> checks;
        std::optional<std::int64_t> failures;
        std::optional<double> uptime_percent;
        std::optional<double> avg_latency_ms;
};

struct AnalyticsReport
{
        AnalyticsWindow window;
        ServiceAnalytics overall;
        std::vector<ServiceAnalytics> services;
};

// Time helpers for the fixed UTC format used everywhere in the databases.
std::string utc_iso_now();
std::string utc_iso_seconds_ago(std::int64_t seconds);
std::optional<std::time_t> parse_utc_timestamp(std::string_view text);
std::string format_utc_timestamp(std::time_t when);

// Fills defaults (to = now, from = to - 7 days when omitted) and validates.
bool parse_analytics_window(
    std::string const & from_input, std::string const & to_input, AnalyticsWindow& out, std::string& error);

// `incidents_db` is the main pinghq database; `history_db` may be null (then
// the check-history fields are nullopt). `services` are (id, name) pairs from
// the live configuration; extra ids found in the data are still reported.
AnalyticsReport compute_analytics(
    SqliteDb& incidents_db,
    SqliteDb* history_db,
    std::vector<std::pair<std::string, std::string>> const & services,
    AnalyticsWindow const & window);
