// Copyright 2026 Jens A. Koch.
// SPDX-License-Identifier: MIT
// This file is part of jakoch/pinghq.

#include "Analytics.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <ctime>
#include <exception>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "core/db/SqliteDb.h"

namespace
{

    std::time_t to_epoch(std::tm* utc)
    {
        namespace chrono = std::chrono;
        chrono::year_month_day const date{
            chrono::year{utc->tm_year + 1900},
            chrono::month{static_cast<unsigned>(utc->tm_mon + 1)},
            chrono::day{static_cast<unsigned>(utc->tm_mday)}};
        auto const time_point = chrono::sys_days{date} + chrono::hours{utc->tm_hour} + chrono::minutes{utc->tm_min} +
                                chrono::seconds{utc->tm_sec};
        return static_cast<std::time_t>(time_point.time_since_epoch().count());
    }

    std::tm to_utc(std::time_t when)
    {
        std::tm utc{};
#ifdef _WIN32
        (void)gmtime_s(&utc, &when);
#else
        (void)gmtime_r(&when, &utc);
#endif
        return utc;
    }

    // Parses the aggregate columns (checks, successes, avg latency) of one row.
    void apply_check_totals(ServiceAnalytics& entry, std::vector<std::string> const & row, std::size_t offset)
    {
        if (row.size() <= offset + 2) {
            return;
        }
        auto const checks = std::stoll(row.at(offset).empty() ? "0" : row.at(offset));
        // SUM(success) is NULL when there are no rows.
        auto const successes = std::stoll(row.at(offset + 1).empty() ? "0" : row.at(offset + 1));
        entry.checks         = checks;
        entry.failures       = checks - successes;
        if (checks > 0) {
            entry.uptime_percent =
                std::round(10000.0 * static_cast<double>(successes) / static_cast<double>(checks)) / 100.0;
        }
        if (!row.at(offset + 2).empty()) {
            entry.avg_latency_ms = std::stod(row.at(offset + 2));
        }
    }

} // namespace

std::string format_utc_timestamp(std::time_t when)
{
    std::tm const utc = to_utc(when);
    std::array<char, 21> buffer{};
    (void)std::strftime(buffer.data(), buffer.size(), "%Y-%m-%dT%H:%M:%SZ", &utc);
    return {buffer.data()};
}

std::string utc_iso_now()
{
    return format_utc_timestamp(std::time(nullptr));
}

std::string utc_iso_seconds_ago(std::int64_t seconds)
{
    return format_utc_timestamp(std::time(nullptr) - static_cast<std::time_t>(seconds));
}

std::optional<std::time_t> parse_utc_timestamp(std::string_view text)
{
    if (text.size() != 20 || text.at(4) != '-' || text.at(7) != '-' || text.at(10) != 'T' || text.at(13) != ':' ||
        text.at(16) != ':' || text.at(19) != 'Z') {
        return std::nullopt;
    }
    int year   = 0;
    int month  = 0;
    int day    = 0;
    int hour   = 0;
    int minute = 0;
    int second = 0;
    // Shape checks above verified separators; verify digit fields explicitly.
    auto const two_digits = [&text](std::size_t offset, int& out) {
        char const hi = text.at(offset);
        char const lo = text.at(offset + 1);
        if (hi < '0' || hi > '9' || lo < '0' || lo > '9') {
            return false;
        }
        out = ((hi - '0') * 10) + (lo - '0');
        return true;
    };
    bool const year_ok = text.at(0) >= '0' && text.at(0) <= '9' && text.at(1) >= '0' && text.at(1) <= '9' &&
                         text.at(2) >= '0' && text.at(2) <= '9' && text.at(3) >= '0' && text.at(3) <= '9';
    if (!year_ok) {
        return std::nullopt;
    }
    year = ((text.at(0) - '0') * 1000) + ((text.at(1) - '0') * 100) + ((text.at(2) - '0') * 10) + (text.at(3) - '0');
    if (!two_digits(5, month) || !two_digits(8, day) || !two_digits(11, hour) || !two_digits(14, minute) ||
        !two_digits(17, second)) {
        return std::nullopt;
    }
    if (month < 1 || month > 12 || day < 1 || day > 31 || hour > 23 || minute > 59 || second > 60) {
        return std::nullopt;
    }
    std::tm utc{};
    utc.tm_year              = year - 1900;
    utc.tm_mon               = month - 1;
    utc.tm_mday              = day;
    utc.tm_hour              = hour;
    utc.tm_min               = minute;
    utc.tm_sec               = second;
    std::time_t const result = to_epoch(&utc);
    if (result == static_cast<std::time_t>(-1)) {
        return std::nullopt;
    }
    // timegm normalizes overflow (e.g. Feb 31); reject values that round-trip
    // to a different day.
    std::tm const normalized = to_utc(result);
    if (normalized.tm_mday != day || normalized.tm_mon != month - 1) {
        return std::nullopt;
    }
    return result;
}

bool parse_analytics_window(
    std::string const & from_input, std::string const & to_input, AnalyticsWindow& out, std::string& error)
{
    std::string const to = to_input.empty() ? utc_iso_now() : to_input;
    auto const to_ts     = parse_utc_timestamp(to);
    if (!to_ts) {
        error = "to must be a UTC timestamp (YYYY-MM-DDTHH:MM:SSZ)";
        return false;
    }
    std::string from = from_input;
    if (from.empty()) {
        from = format_utc_timestamp(*to_ts - (7 * 86400));
    }
    auto const from_ts = parse_utc_timestamp(from);
    if (!from_ts) {
        error = "from must be a UTC timestamp (YYYY-MM-DDTHH:MM:SSZ)";
        return false;
    }
    if (*from_ts > *to_ts) {
        error = "from must not be after to";
        return false;
    }
    out.from = from;
    out.to   = to;
    return true;
}

AnalyticsReport compute_analytics(
    SqliteDb& incidents_db,
    SqliteDb* history_db,
    std::vector<std::pair<std::string, std::string>> const & services,
    AnalyticsWindow const & window)
{
    AnalyticsReport report;
    report.window      = window;
    auto const from_ts = parse_utc_timestamp(window.from);
    auto const to_ts   = parse_utc_timestamp(window.to);
    if (!from_ts || !to_ts) {
        return report; // the HTTP layer validates first
    }
    std::time_t const now = std::time(nullptr);

    std::map<std::string, std::size_t> index;
    for (auto const& [id, name] : services) {
        if (index.contains(id)) {
            continue;
        }
        index.emplace(id, report.services.size());
        ServiceAnalytics entry;
        entry.service_id = id;
        entry.name       = name;
        report.services.push_back(std::move(entry));
    }
    auto ensure = [&report, &index](std::string const & id) -> ServiceAnalytics& {
        auto const it = index.find(id);
        if (it != index.end()) {
            return report.services.at(it->second);
        }
        index.emplace(id, report.services.size());
        ServiceAnalytics entry;
        entry.service_id = id;
        report.services.push_back(std::move(entry));
        return report.services.back();
    };

    // MTTR needs running sums; the public struct only exposes the mean.
    std::map<std::string, std::pair<std::int64_t, int>> mttr; // id -> {sum, count}
    std::pair<std::int64_t, int> overall_mttr{0, 0};

    auto const incident_rows =
        incidents_db.query("SELECT service_id, opened_at, closed_at FROM incidents WHERE opened_at <= ?", {window.to});
    for (auto const & row : incident_rows) {
        if (row.size() < 3) {
            continue;
        }
        auto const opened = parse_utc_timestamp(row.at(1));
        if (!opened) {
            continue;
        }
        std::optional<std::time_t> closed;
        if (!row.at(2).empty()) {
            closed = parse_utc_timestamp(row.at(2));
        }
        auto& service      = ensure(row.at(0));
        bool const is_open = !closed.has_value();
        if (is_open) {
            ++service.incidents_open;
            ++report.overall.incidents_open;
        } else if (*closed >= *from_ts && *closed <= *to_ts) {
            ++service.incidents_closed;
            ++report.overall.incidents_closed;
            // Unresolved incidents are excluded; only closures inside the
            // window contribute to MTTR.
            auto& sum = mttr.try_emplace(row.at(0)).first->second;
            sum.first += *closed - *opened;
            ++sum.second;
            overall_mttr.first += *closed - *opened;
            ++overall_mttr.second;
        }

        // Downtime is clipped to the requested window.
        std::time_t const start = std::max(*opened, *from_ts);
        std::time_t const end   = std::min(is_open ? std::min(now, *to_ts) : *closed, *to_ts);
        if (end > start) {
            auto const seconds = static_cast<std::int64_t>(end - start);
            service.downtime_seconds += seconds;
            report.overall.downtime_seconds += seconds;
            service.longest_incident_seconds        = std::max(service.longest_incident_seconds, seconds);
            report.overall.longest_incident_seconds = std::max(report.overall.longest_incident_seconds, seconds);
        }
    }
    for (auto& service : report.services) {
        if (auto const it = mttr.find(service.service_id); it != mttr.end() && it->second.second > 0) {
            service.mttr_seconds = it->second.first / it->second.second;
        }
    }
    if (overall_mttr.second > 0) {
        report.overall.mttr_seconds = overall_mttr.first / overall_mttr.second;
    }

    // Check history is best-effort: a missing database or table leaves the
    // check fields null instead of failing the report.
    if (history_db != nullptr && history_db->open()) {
        try {
            auto const grouped = history_db->query(
                "SELECT service_id, COUNT(*), SUM(success), AVG(latency_ms) FROM check_results "
                "WHERE checked_at >= ? AND checked_at <= ? GROUP BY service_id",
                {window.from, window.to});
            for (auto const & row : grouped) {
                if (row.empty()) {
                    continue;
                }
                apply_check_totals(ensure(row.at(0)), row, 1);
            }
            auto const totals = history_db->query(
                "SELECT COUNT(*), SUM(success), AVG(latency_ms) FROM check_results "
                "WHERE checked_at >= ? AND checked_at <= ?",
                {window.from, window.to});
            if (!totals.empty()) {
                apply_check_totals(report.overall, totals.at(0), 0);
            }
        } catch (std::exception const &) {
            // locked or missing table: keep the incident-only picture
        }
    }
    return report;
}
