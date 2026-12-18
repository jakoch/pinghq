// Copyright 2026 Jens A. Koch.
// SPDX-License-Identifier: MIT
// This file is part of jakoch/pinghq.

#include "AlertDetector.h"

#include <array>
#include <chrono>
#include <ctime>
#include <string>
#include <unordered_map>
#include <vector>

#include "core/alert/AlertManager.h"
#include "core/config/Config.h"
#include "core/config/Service.h"
#include "core/storage/Storage.h"

namespace
{

    // Derived alert state: maintenance wins over the underlying check status.
    std::string alert_state(ServiceSnapshot const & snapshot)
    {
        if (snapshot.is_in_maintenance) {
            return "maintenance";
        }
        switch (snapshot.status) {
        case ServiceStatus::Up:
            return "up";
        case ServiceStatus::Down:
            return "down";
        case ServiceStatus::Unknown:
        default:
            return "unknown";
        }
    }

    // UTC ISO-8601, whole seconds, e.g. 2026-11-28T12:00:00Z.
    std::string utc_timestamp()
    {
        std::time_t const now = std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
        std::tm utc{};
#ifdef _WIN32
        (void)gmtime_s(&utc, &now);
#else
        (void)gmtime_r(&now, &utc);
#endif
        std::array<char, 32> buffer{};
        (void)std::strftime(buffer.data(), buffer.size(), "%Y-%m-%dT%H:%M:%SZ", &utc);
        return {buffer.data()};
    }

} // namespace

std::vector<AlertEvent> detect_transitions(
    Storage const & storage, std::unordered_map<std::string, std::string>& last_state, AlertConfig const & config)
{
    std::vector<AlertEvent> events;
    // One coherent view per call: services can change status while we iterate.
    auto const snapshots = storage.snapshot();

    for (auto const & snapshot : snapshots) {
        std::string const current = alert_state(snapshot);
        auto [it, inserted]       = last_state.try_emplace(snapshot.id, current);
        if (inserted) {
            continue; // first observation seeds the map without an event
        }

        std::string const previous = it->second;
        if (previous == current) {
            continue; // dedup repeated checks with unchanged state
        }
        it->second = current;

        // Startup warm-up: never alert on the first real observation after an
        // unknown state. A transition *to* unknown is silent (rule 5).
        if (previous == "unknown") {
            continue;
        }

        if (previous == "maintenance" || current == "maintenance") {
            if (!config.on_maintenance) {
                continue;
            }
        } else if (current == "down") {
            if (!config.on_down) {
                continue;
            }
        } else if (previous == "down" && current == "up") {
            if (!config.on_recovery) {
                continue;
            }
        } else {
            continue;
        }

        events.push_back(
            AlertEvent{
                .service_id     = snapshot.id,
                .service_name   = snapshot.name,
                .previous_state = previous,
                .current_state  = current,
                .error_message  = snapshot.error_message,
                .latency_ms     = snapshot.latency_ms,
                .timestamp      = utc_timestamp()});
    }
    return events;
}
