// Copyright 2026 Jens A. Koch.
// SPDX-License-Identifier: MIT
// This file is part of jakoch/pinghq.

#pragma once

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

#include "core/config/Config.h"
#include "core/config/Service.h"
#include "core/storage/Storage.h"

enum class FlapUpdateKind : std::uint8_t
{
    Started,
    Transition,
    Stopped
};

struct FlapUpdate
{
        FlapUpdateKind kind = FlapUpdateKind::Started;
        std::string service_id;
        std::string service_name;
        std::string error_message;
        ServiceStatus status          = ServiceStatus::Unknown;
        ServiceStatus previous_status = ServiceStatus::Unknown;
        double latency_ms             = 0.0;
        int transition_count          = 0;
        int window_seconds            = 0;
        int episode_seconds           = 0;
};

// Detects services whose check status flips too often. Flapping is a modifier
// on top of ServiceStatus, never a status itself. A service enters after
// `start_threshold` check-driven Up<->Down transitions inside `window_seconds`
// and leaves after `stability_seconds` with no transitions. State is in-memory.
class FlapDetector
{
    public:
        static constexpr std::size_t kCapacity = 16;

        explicit FlapDetector(FlapConfig config = {});
        void configure(FlapConfig config);
        void reset();

        std::vector<FlapUpdate> observe(
            std::vector<ServiceSnapshot> const & snapshots, std::chrono::steady_clock::time_point now);

        bool is_flapping(std::string const & service_id) const;

    private:
        struct History
        {
                ServiceStatus last_status   = ServiceStatus::Unknown;
                std::uint64_t last_revision = 0;
                bool seeded                 = false;
                bool flapping               = false;
                std::chrono::steady_clock::time_point flap_started;
                std::chrono::steady_clock::time_point last_transition;
                std::array<std::chrono::steady_clock::time_point, kCapacity> transitions{};
                std::size_t next        = 0;
                std::size_t size        = 0;
                int episode_transitions = 0;
        };

        FlapConfig config_;
        std::unordered_map<std::string, History> history_;
};
