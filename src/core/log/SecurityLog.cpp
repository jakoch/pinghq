// Copyright 2026 Jens A. Koch.
// SPDX-License-Identifier: MIT
// This file is part of jakoch/pinghq.

#include "SecurityLog.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <ctime>
#include <iostream>
#include <mutex>
#include <string>
#include <string_view>

namespace
{
    constexpr std::size_t kMaxFieldBytes = 200;

    std::string utc_now()
    {
        auto const now = std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
        std::tm utc{};
#ifdef _WIN32
        (void)gmtime_s(&utc, &now);
#else
        (void)gmtime_r(&now, &utc);
#endif
        std::array<char, 32> buffer{};
        (void)std::strftime(buffer.data(), buffer.size(), "%Y-%m-%dT%H:%M:%SZ", &utc);
        return buffer.data();
    }

    void append_field(std::string& line, std::string_view name, std::string_view value)
    {
        std::string const clean = sanitize_log_field(value);
        if (!clean.empty()) {
            line += ' ';
            line += name;
            line += '=';
            line += clean;
        }
    }

    std::mutex log_mutex;
} // namespace

// Control characters would let a crafted username forge log lines.
std::string sanitize_log_field(std::string_view value)
{
    std::string out;
    out.reserve(std::min(value.size(), kMaxFieldBytes));
    for (char const ch : value.substr(0, kMaxFieldBytes)) {
        auto const byte = static_cast<unsigned char>(ch);
        out.push_back(byte < 0x20U || byte == 0x7fU ? ' ' : ch);
    }
    return out;
}

std::string format_security_event(SecurityEvent const & event)
{
    std::string line = utc_now() + " pinghq security";
    append_field(line, "event", event.event);
    append_field(line, "outcome", event.outcome);
    append_field(line, "actor", event.actor);
    append_field(line, "ip", event.ip);
    append_field(line, "detail", event.detail);
    return line;
}

void log_security_event(SecurityEvent const & event)
{
    std::scoped_lock const lock(log_mutex);
    std::cerr << format_security_event(event) << '\n';
}
