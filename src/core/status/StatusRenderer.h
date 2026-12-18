// Copyright 2025-2026 Jens A. Koch.
// SPDX-License-Identifier: MIT
// This file is part of jakoch/pinghq.

#pragma once

#include <string>
#include <string_view>
#include <vector>

class Storage;
struct Config;
struct IncidentSnapshot;

// Placeholder for a per-response CSP nonce: the web server substitutes it
// before sending, and the file reports strip the nonce attribute.
inline constexpr std::string_view kCspNoncePlaceholder = "__CSP_NONCE__";

// Generates the static status reports from a storage snapshot.
class StatusRenderer
{
    public:
        std::string render_json(Storage const & storage) const;
        std::string render_html(Storage const & storage) const;
        std::string render_html(Storage const & storage, int refresh_seconds) const;
        std::string render_html(
            Storage const & storage,
            int refresh_seconds,
            std::vector<IncidentSnapshot> const & incidents,
            std::string_view csrf_token) const;
        void write_reports(Storage const & storage, Config const & config) const;
};
