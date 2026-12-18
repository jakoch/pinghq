// Copyright 2026 Jens A. Koch.
// SPDX-License-Identifier: MIT
// This file is part of jakoch/pinghq.

#include "FlapDetector.h"

#include <chrono>
#include <cstddef>
#include <string>
#include <utility>
#include <vector>

#include "core/config/Config.h"
#include "core/config/Service.h"
#include "core/storage/Storage.h"

namespace
{

    bool is_up_down(ServiceStatus from, ServiceStatus to)
    {
        if (from == to) {
            return false;
        }
        bool const from_ok = from == ServiceStatus::Up || from == ServiceStatus::Down;
        bool const to_ok   = to == ServiceStatus::Up || to == ServiceStatus::Down;
        return from_ok && to_ok;
    }

} // namespace

FlapDetector::FlapDetector(FlapConfig config) : config_(config)
{
}

void FlapDetector::configure(FlapConfig config)
{
    config_ = config;
    reset();
}

void FlapDetector::reset()
{
    history_.clear();
}

bool FlapDetector::is_flapping(std::string const & service_id) const
{
    auto it = history_.find(service_id);
    return it != history_.end() && it->second.flapping;
}

std::vector<FlapUpdate> FlapDetector::observe(
    std::vector<ServiceSnapshot> const & snapshots, std::chrono::steady_clock::time_point now)
{
    std::vector<FlapUpdate> updates;
    if (!config_.enabled) {
        return updates;
    }

    auto const window    = std::chrono::seconds(config_.window_seconds);
    auto const stability = std::chrono::seconds(config_.stability_seconds);

    for (auto const & snap : snapshots) {
        auto& h = history_[snap.id];

        bool transition        = false;
        ServiceStatus previous = h.last_status;

        if (!h.seeded) {
            // First sight seeds silently; nothing before it can count.
            h.last_status   = snap.status;
            h.last_revision = snap.status_revision;
            h.seeded        = true;
        } else if (snap.status_revision == h.last_revision) {
            // Manual incident overrides keep the revision; ignore any diff.
        } else {
            previous        = h.last_status;
            h.last_status   = snap.status;
            h.last_revision = snap.status_revision;
            transition      = is_up_down(previous, snap.status);
        }

        if (transition) {
            // Push into the fixed ring.
            h.transitions.at(h.next) = now;
            h.next                   = (h.next + 1) % kCapacity;
            if (h.size < kCapacity) {
                ++h.size;
            }
            h.last_transition = now;

            FlapUpdate u;
            u.service_id      = snap.id;
            u.service_name    = snap.name;
            u.error_message   = snap.error_message;
            u.status          = snap.status;
            u.previous_status = previous;
            u.latency_ms      = snap.latency_ms;
            u.window_seconds  = config_.window_seconds;

            if (h.flapping) {
                ++h.episode_transitions;
                u.kind             = FlapUpdateKind::Transition;
                u.transition_count = h.episode_transitions;
                updates.push_back(std::move(u));
                continue; // a transition resets the stability clock; no stop check
            }

            // Count ring entries inside the window.
            auto const cutoff = now - window;
            int in_window     = 0;
            for (std::size_t i = 0; i < h.size; ++i) {
                if (h.transitions.at(i) >= cutoff) {
                    ++in_window;
                }
            }

            if (in_window >= config_.start_threshold) {
                h.flapping            = true;
                h.flap_started        = now;
                h.episode_transitions = in_window;
                u.kind                = FlapUpdateKind::Started;
                u.transition_count    = in_window;
                updates.push_back(std::move(u));
            }
            continue;
        }

        // No transition this observation: check the stability deadline.
        if (h.flapping && now - h.last_transition >= stability) {
            FlapUpdate u;
            u.kind             = FlapUpdateKind::Stopped;
            u.service_id       = snap.id;
            u.service_name     = snap.name;
            u.error_message    = snap.error_message;
            u.status           = snap.status;
            u.previous_status  = snap.status;
            u.latency_ms       = snap.latency_ms;
            u.transition_count = h.episode_transitions;
            u.window_seconds   = config_.window_seconds;
            u.episode_seconds =
                static_cast<int>(std::chrono::duration_cast<std::chrono::seconds>(now - h.flap_started).count());
            updates.push_back(std::move(u));

            h.flapping            = false;
            h.next                = 0;
            h.size                = 0;
            h.episode_transitions = 0;
            h.flap_started        = {};
            h.last_transition     = {};
        }
    }

    return updates;
}
