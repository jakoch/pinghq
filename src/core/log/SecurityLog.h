// Copyright 2026 Jens A. Koch.
// SPDX-License-Identifier: MIT
// This file is part of jakoch/pinghq.

#pragma once

#include <string>
#include <string_view>

// One security-relevant event. Fields are sanitized and written as a single
// key=value line to stderr (and therefore to `docker logs`).
struct SecurityEvent
{
        std::string_view event;   // login, login_oidc, logout, password_change, csrf, rate_limit, ...
        std::string_view outcome; // success, failure, denied, limited
        std::string_view actor;   // username attempted or acting user
        std::string_view ip;      // resolved client IP
        std::string_view detail;  // route or section; never form values

        SecurityEvent(
            std::string_view event_,
            std::string_view outcome_,
            std::string_view actor_  = {},
            std::string_view ip_     = {},
            std::string_view detail_ = {}) :
            event(event_), outcome(outcome_), actor(actor_), ip(ip_), detail(detail_)
        {
        }
};

// The sanitized line without a trailing newline. Exposed for tests.
std::string format_security_event(SecurityEvent const & event);

// Replaces control characters and caps the length; use for any free-text
// value written to a log line.
std::string sanitize_log_field(std::string_view value);

void log_security_event(SecurityEvent const & event);
