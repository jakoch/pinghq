// Copyright 2025-2026 Jens A. Koch.
// SPDX-License-Identifier: MIT
// This file is part of jakoch/pinghq.

#include "MetricsRenderer.h"

#include <cmath>
#include <cstddef>
#include <iomanip>
#include <ios>
#include <sstream>
#include <string>
#include <string_view>

#include "core/config/Service.h"
#include "core/storage/Storage.h"

namespace
{

    // Prometheus label values escape backslash, double quote, and newline.
    std::string label_escape(std::string_view text)
    {
        std::string out;
        out.reserve(text.size());
        for (char const ch : text) {
            switch (ch) {
            case '\\':
                out += "\\\\";
                break;
            case '"':
                out += "\\\"";
                break;
            case '\n':
                out += "\\n";
                break;
            default:
                out.push_back(ch);
                break;
            }
        }
        return out;
    }

    std::string latency_string(double latency_ms)
    {
        if (!std::isfinite(latency_ms)) {
            latency_ms = 0.0;
        }
        std::ostringstream out;
        out << std::fixed << std::setprecision(3) << latency_ms;
        return out.str();
    }

} // namespace

std::string render_metrics(Storage const & storage)
{
    auto const services = storage.snapshot();

    std::size_t up      = 0;
    std::size_t down    = 0;
    std::size_t unknown = 0;
    for (auto const & svc : services) {
        switch (svc.status) {
        case ServiceStatus::Up:
            ++up;
            break;
        case ServiceStatus::Down:
            ++down;
            break;
        case ServiceStatus::Unknown:
            ++unknown;
            break;
        }
    }

    std::ostringstream out;
    out << "# HELP pinghq_services_total Number of configured services\n"
           "# TYPE pinghq_services_total gauge\n"
           "pinghq_services_total "
        << services.size() << '\n'
        << "# HELP pinghq_services_up Services currently up\n"
           "# TYPE pinghq_services_up gauge\n"
           "pinghq_services_up "
        << up << '\n'
        << "# HELP pinghq_services_down Services currently down\n"
           "# TYPE pinghq_services_down gauge\n"
           "pinghq_services_down "
        << down << '\n'
        << "# HELP pinghq_services_unknown Services not yet checked\n"
           "# TYPE pinghq_services_unknown gauge\n"
           "pinghq_services_unknown "
        << unknown << '\n';

    out << "# HELP pinghq_service_up Per-service up state\n"
           "# TYPE pinghq_service_up gauge\n";
    for (auto const & svc : services) {
        out << "pinghq_service_up{id=\"" << label_escape(svc.id) << "\"} " << (svc.status == ServiceStatus::Up ? 1 : 0)
            << '\n';
    }

    out << "# HELP pinghq_service_flapping Per-service flapping state\n"
           "# TYPE pinghq_service_flapping gauge\n";
    for (auto const & svc : services) {
        out << "pinghq_service_flapping{id=\"" << label_escape(svc.id) << "\"} " << (svc.is_flapping ? 1 : 0) << '\n';
    }

    out << "# HELP pinghq_service_latency_ms Last check latency in milliseconds\n"
           "# TYPE pinghq_service_latency_ms gauge\n";
    for (auto const & svc : services) {
        out << "pinghq_service_latency_ms{id=\"" << label_escape(svc.id) << "\"} " << latency_string(svc.latency_ms)
            << '\n';
    }

    return out.str();
}
