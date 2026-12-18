// Copyright 2025-2026 Jens A. Koch.
// SPDX-License-Identifier: MIT
// This file is part of jakoch/pinghq.

#include "Storage.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <ctime>
#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include "core/check/CheckResult.h"
#include "core/config/Service.h"

namespace
{

    // UTC ISO-8601, whole seconds, e.g. 2026-11-28T12:00:00Z. Fixed 20 chars.
    std::array<char, 20> utc_timestamp()
    {
        std::time_t const now = std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
        std::tm utc{};
#ifdef _WIN32
        (void)gmtime_s(&utc, &now);
#else
        (void)gmtime_r(&now, &utc);
#endif
        std::array<char, 21> buffer{};
        (void)std::strftime(buffer.data(), buffer.size(), "%Y-%m-%dT%H:%M:%SZ", &utc);
        std::array<char, 20> result{};
        std::copy_n(buffer.data(), result.size(), result.data());
        return result;
    }

} // namespace

void Storage::set_services(std::vector<std::shared_ptr<Service>> const & services)
{
    services_ = services;
    revision_.store(0, std::memory_order_release);
}

std::vector<std::shared_ptr<Service>> const & Storage::services_view() const
{
    return services_;
}

void Storage::commit(Service& svc, CheckResult const & result)
{
    {
        std::scoped_lock const lock(svc.mutex);
        svc.latency_ms   = result.latency_ms;
        svc.last_checked = utc_timestamp();
        if (result.success) {
            svc.error_message.clear();
            svc.consecutive_successes++;
            svc.consecutive_failures = 0;
        } else {
            svc.error_message = result.error_message;
            svc.consecutive_failures++;
            svc.consecutive_successes = 0;
        }
        // An active incident owns the displayed status; checks still update
        // latency, last_checked, errors and counters, but must not overwrite it.
        if (!svc.status_before_incident.has_value()) {
            ServiceStatus next = svc.status;
            if (result.success) {
                next = ServiceStatus::Up;
            } else if (svc.consecutive_failures >= svc.failure_threshold) {
                next = ServiceStatus::Down;
            }
            if (next != svc.status) {
                svc.status = next;
                ++svc.status_revision;
            }
        }
    }
    revision_.fetch_add(1, std::memory_order_release);
}

void Storage::set_flap_state(std::string const & service_id, bool is_flapping, int transition_count)
{
    for (auto const & svc : services_) {
        if (svc->id != service_id) {
            continue;
        }

        bool changed = false;
        {
            std::scoped_lock const lock(svc->mutex);
            if (is_flapping && !svc->is_flapping) {
                svc->flap_started_at = utc_timestamp();
                changed              = true;
            } else if (!is_flapping && svc->is_flapping) {
                svc->flap_started_at.reset();
                changed = true;
            }
            if (svc->is_flapping != is_flapping) {
                svc->is_flapping = is_flapping;
                changed          = true;
            }
            if (svc->flap_transition_count != transition_count) {
                svc->flap_transition_count = transition_count;
                changed                    = true;
            }
        }
        if (changed) {
            revision_.fetch_add(1, std::memory_order_release);
        }
        return;
    }
}

std::vector<ServiceSnapshot> Storage::snapshot() const
{
    std::vector<ServiceSnapshot> snaps;
    snaps.reserve(services_.size());
    for (auto const & svc : services_) {
        ServiceSnapshot snap;
        std::scoped_lock const lock(svc->mutex);
        snap.id                    = svc->id;
        snap.name                  = svc->name;
        snap.target                = svc->target;
        snap.method                = svc->method;
        snap.last_checked          = svc->last_checked;
        snap.error_message         = svc->error_message;
        snap.type                  = svc->type;
        snap.status                = svc->status;
        snap.is_in_maintenance     = svc->is_in_maintenance;
        snap.maintenance           = svc->maintenance;
        snap.incident_maintenance  = svc->incident_maintenance;
        snap.port                  = svc->port;
        snap.interval              = svc->interval;
        snap.timeout               = svc->timeout;
        snap.failure_threshold     = svc->failure_threshold;
        snap.consecutive_failures  = svc->consecutive_failures;
        snap.consecutive_successes = svc->consecutive_successes;
        snap.flap_transition_count = svc->flap_transition_count;
        snap.status_revision       = svc->status_revision;
        snap.latency_ms            = svc->latency_ms;
        snap.expected_status_codes = svc->expected_status_codes;
        snap.tags                  = svc->tags;
        snap.flap_started_at       = svc->flap_started_at;
        snap.is_flapping           = svc->is_flapping;
        snaps.push_back(std::move(snap));
    }
    return snaps;
}

std::uint64_t Storage::revision() const
{
    return revision_.load(std::memory_order_acquire);
}

void Storage::touch()
{
    revision_.fetch_add(1, std::memory_order_release);
}
