// Copyright 2026 Jens A. Koch.
// SPDX-License-Identifier: MIT
// This file is part of jakoch/pinghq.

#pragma once

#include <array>
#include <cstdint>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

// UTC ISO-8601 timestamp "YYYY-MM-DDTHH:MM:SSZ" (20 chars), inline; no heap.
// nullopt = no check has completed yet.
using LastChecked = std::optional<std::array<char, 20>>;

enum class CheckType : std::uint8_t
{
    Http,
    Tcp,
    Icmp,
    Custom
};

enum class ServiceStatus : std::uint8_t
{
    Unknown,
    Up,
    Down
};

struct Service
{
        // Layout packed: 8-aligned (strings, vectors, double, then ints) first,
        // 1-byte scalars after, std::mutex (8-aligned) last.

        // Immutable configuration fields.
        std::string id;
        std::string name;
        std::string target;
        std::string method;
        std::string error_message;

        // Empty means no explicit allow-list: checks use the 200-399 default,
        // i.e. an omitted field and an explicit [] are equivalent.
        std::vector<int> expected_status_codes;
        std::vector<std::string> tags;

        double latency_ms = 0.0;

        // Check-driven status changes only; manual incident overrides never
        // touch this. Used by flap detection instead of raw status diffs.
        std::uint64_t status_revision = 0;

        // -1 means derive the port from target at check time (mongoose for HTTP).
        int port                  = -1;
        int interval              = 60;
        int timeout               = 5;
        int failure_threshold     = 2;
        int consecutive_failures  = 0;
        int consecutive_successes = 0;
        int flap_transition_count = 0;

        // Mutable status fields; guard these with mutex.
        LastChecked last_checked;
        // Set while flapping; optional 20-char UTC timestamp of episode start.
        LastChecked flap_started_at;
        // Set while an incident is open: preserves the pre-incident status and
        // tells Storage::commit not to overwrite it.
        std::optional<ServiceStatus> status_before_incident;
        CheckType type       = CheckType::Http;
        ServiceStatus status = ServiceStatus::Unknown;
        // config: service ships in maintenance; never cleared by incidents
        bool maintenance = false;
        // runtime: active maintenance incident
        bool incident_maintenance = false;
        // effective output = maintenance || incident_maintenance
        bool is_in_maintenance = false;
        bool is_flapping       = false;

        std::mutex mutex;

        Service()                           = default;
        Service(Service const &)            = delete;
        Service& operator=(Service const &) = delete;
        Service(Service&&)                  = delete;
        Service& operator=(Service&&)       = delete;
};
