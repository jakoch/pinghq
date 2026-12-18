// Copyright 2025-2026 Jens A. Koch.
// SPDX-License-Identifier: MIT
// This file is part of jakoch/pinghq.

#pragma once

#include <atomic>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "core/check/CheckResult.h"
#include "core/config/Service.h"

// Plain, copyable view of a service's configuration and current status.
struct ServiceSnapshot
{
        // Layout packed: 8-aligned first, 1-byte scalars last.
        std::string id;
        std::string name;
        std::string target;
        std::string method;
        std::string error_message;
        std::vector<int> expected_status_codes;
        std::vector<std::string> tags;
        double latency_ms             = 0.0;
        std::uint64_t status_revision = 0;
        int port                      = -1;
        int interval                  = 60;
        int timeout                   = 5;
        int failure_threshold         = 2;
        int consecutive_failures      = 0;
        int consecutive_successes     = 0;
        int flap_transition_count     = 0;
        LastChecked last_checked;
        LastChecked flap_started_at;
        CheckType type            = CheckType::Http;
        ServiceStatus status      = ServiceStatus::Unknown;
        bool is_in_maintenance    = false;
        bool is_flapping          = false;
        bool maintenance          = false;
        bool incident_maintenance = false;
};

class Storage
{
    public:
        void set_services(std::vector<std::shared_ptr<Service>> const & services);
        std::vector<std::shared_ptr<Service>> const & services_view() const;
        void commit(Service& svc, CheckResult const & result);
        void set_flap_state(std::string const & service_id, bool is_flapping, int transition_count);
        std::vector<ServiceSnapshot> snapshot() const;
        std::uint64_t revision() const;
        // Signals an out-of-band change (incident overrides) to revision watchers.
        void touch();

    private:
        std::vector<std::shared_ptr<Service>> services_;
        std::atomic<std::uint64_t> revision_{0};
};
