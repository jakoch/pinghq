// Copyright 2025-2026 Jens A. Koch.
// SPDX-License-Identifier: MIT
// This file is part of jakoch/pinghq.

#include "StatusRenderer.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <ios>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

#include <fmt/format.h>

#include "core/config/Config.h"
#include "core/config/Service.h"
#include "core/incident/IncidentManager.h"
#include "core/storage/Storage.h"
#include "core/web/UiStyles.h"

namespace
{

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

    // Escapes only what JSON requires; UTF-8 bytes are passed through unchanged.
    std::string json_escape(std::string_view text)
    {
        std::string out;
        out.reserve(text.size());
        for (char const ch : text) {
            auto const c = static_cast<unsigned char>(ch);
            switch (c) {
            case '"':
                out += "\\\"";
                break;
            case '\\':
                out += "\\\\";
                break;
            case '\b':
                out += "\\b";
                break;
            case '\f':
                out += "\\f";
                break;
            case '\n':
                out += "\\n";
                break;
            case '\r':
                out += "\\r";
                break;
            case '\t':
                out += "\\t";
                break;
            default:
                if (c < 0x20) {
                    out += fmt::format("\\u{:04x}", static_cast<unsigned int>(c));
                } else {
                    out.push_back(static_cast<char>(c));
                }
                break;
            }
        }
        return out;
    }

    std::string html_escape(std::string_view text)
    {
        std::string out;
        out.reserve(text.size());
        for (char const c : text) {
            switch (c) {
            case '&':
                out += "&amp;";
                break;
            case '<':
                out += "&lt;";
                break;
            case '>':
                out += "&gt;";
                break;
            case '"':
                out += "&quot;";
                break;
            case '\'':
                out += "&#39;";
                break;
            default:
                out.push_back(c);
                break;
            }
        }
        return out;
    }

    std::string_view type_name(CheckType type)
    {
        switch (type) {
        case CheckType::Http:
            return "http";
        case CheckType::Tcp:
            return "tcp";
        case CheckType::Icmp:
            return "icmp";
        case CheckType::Custom:
            return "custom";
        }
        return "http";
    }

    std::string_view status_name(ServiceStatus status)
    {
        switch (status) {
        case ServiceStatus::Up:
            return "up";
        case ServiceStatus::Down:
            return "down";
        case ServiceStatus::Unknown:
            return "unknown";
        }
        return "unknown";
    }

    // down > degraded > up; an empty list is up.
    std::string_view aggregate_status(std::vector<ServiceSnapshot> const & services)
    {
        bool degraded = false;
        for (auto const & svc : services) {
            if (svc.status == ServiceStatus::Down) {
                return "down";
            }
            if (svc.status == ServiceStatus::Unknown || svc.is_in_maintenance || svc.is_flapping) {
                degraded = true;
            }
        }
        return degraded ? "degraded" : "up";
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

    void write_file(std::filesystem::path const & path, std::string const & contents)
    {
        if (path.has_parent_path()) {
            std::error_code ec;
            (void)std::filesystem::create_directories(path.parent_path(), ec);
        }
        std::ofstream out(path, std::ios::binary | std::ios::trunc);
        if (!out) {
            throw std::runtime_error("cannot open report file: " + path.string());
        }
        out.write(contents.data(), static_cast<std::streamsize>(contents.size()));
        out.close();
        if (!out) {
            throw std::runtime_error("cannot write report file: " + path.string());
        }
    }

    // Absolute report paths are used as given; relative ones live under data_dir
    // (the only writable path in the container).
    std::filesystem::path report_path(std::string const & data_dir, std::string const & path)
    {
        std::filesystem::path candidate(path);
        if (candidate.is_absolute()) {
            return candidate;
        }
        return std::filesystem::path(data_dir) / candidate;
    }

} // namespace

std::string StatusRenderer::render_json(Storage const & storage) const
{
    auto const services     = storage.snapshot();
    auto const generated_at = utc_timestamp();

    std::ostringstream out;
    out << R"({"generated_at": ")" << json_escape(generated_at) << R"(", "status": ")" << aggregate_status(services)
        << R"(", "services": [)";
    bool first = true;
    for (auto const & svc : services) {
        if (!first) {
            out << ", ";
        }
        first = false;
        out << R"({"id": ")" << json_escape(svc.id) << R"(", "name": ")" << json_escape(svc.name) << R"(", "type": ")"
            << type_name(svc.type) << R"(", "status": ")" << status_name(svc.status) << R"(", "last_checked": )";
        if (!svc.last_checked.has_value()) {
            out << "null";
        } else {
            auto const & stamp = *svc.last_checked;
            out << '"' << json_escape(std::string_view(stamp.data(), stamp.size())) << '"';
        }
        out << ", \"is_flapping\": " << (svc.is_flapping ? "true" : "false") << ", \"flap_started_at\": ";
        if (!svc.flap_started_at.has_value()) {
            out << "null";
        } else {
            auto const & stamp = *svc.flap_started_at;
            out << '"' << json_escape(std::string_view(stamp.data(), stamp.size())) << '"';
        }
        out << ", \"flap_transition_count\": " << svc.flap_transition_count
            << ", \"latency_ms\": " << latency_string(svc.latency_ms) << R"(, "error_message": ")"
            << json_escape(svc.error_message) << R"(", "tags": [)";
        bool first_tag = true;
        for (auto const & tag : svc.tags) {
            if (!first_tag) {
                out << ", ";
            }
            first_tag = false;
            out << '"' << json_escape(tag) << '"';
        }
        out << "]}";
    }
    out << "]}";
    return out.str();
}

std::string StatusRenderer::render_html(Storage const & storage) const
{
    return render_html(storage, 0, {}, {});
}

std::string StatusRenderer::render_html(Storage const & storage, int refresh_seconds) const
{
    return render_html(storage, refresh_seconds, {}, {});
}

std::string StatusRenderer::render_html(
    Storage const & storage,
    int refresh_seconds,
    std::vector<IncidentSnapshot> const & incidents,
    std::string_view csrf_token) const
{
    auto const services      = storage.snapshot();
    auto const generated_at  = utc_timestamp();
    auto const escaped_token = html_escape(csrf_token);
    auto const overall       = aggregate_status(services);

    std::size_t up_count       = 0;
    std::size_t down_count     = 0;
    std::size_t degraded_count = 0;
    for (auto const & svc : services) {
        if (svc.status == ServiceStatus::Down) {
            ++down_count;
        } else if (svc.status == ServiceStatus::Unknown || svc.is_in_maintenance || svc.is_flapping) {
            ++degraded_count;
        } else {
            ++up_count;
        }
    }
    auto const open_incident_count = std::ranges::count_if(incidents, [](IncidentSnapshot const & incident) {
        return incident.closed_at.empty();
    });

    std::string overall_label = "All systems operational";
    if (overall == "down") {
        overall_label = "Service disruption detected";
    } else if (overall == "degraded") {
        overall_label = "Degraded performance";
    }

    std::ostringstream out;
    out << "<!DOCTYPE html>\n"
           "<html lang=\"en\">\n"
           "<head>\n"
           "<meta charset=\"utf-8\">\n";
    if (refresh_seconds > 0) {
        out << "<meta http-equiv=\"refresh\" content=\"" << refresh_seconds << "\">\n";
    }
    out << "<meta name=\"viewport\" content=\"width=device-width, initial-scale=1\">\n"
           "<title>pinghq status</title>\n"
           "<style nonce=\""
        << kCspNoncePlaceholder << "\">" << kSharedStyles
        << "</style>\n"
           "</head>\n"
           "<body>\n"
           "<div class=\"public-shell\">\n"
           "<header class=\"public-header\">\n"
           "<a class=\"public-brand\" href=\"/\">"
        << R"(<span class="brand-mark" aria-hidden="true"><svg viewBox="0 0 24 24" fill="none" )"
        << R"(stroke="currentColor" stroke-width="2" stroke-linecap="round" stroke-linejoin="round">)"
        << R"(<path d="M3 13h3l2-5 3 9 2-6h3"/><path d="M19 13h2"/></svg></span>)"
        << "<span>pinghq</span></a>\n";
    if (!csrf_token.empty()) {
        out << "<nav class=\"auth-nav\" aria-label=\"Admin\">\n"
               "<a href=\"/admin/config\">Admin overview</a>\n"
               "<a href=\"/admin/password\">Change password</a>\n"
               "<form method=\"post\" action=\"/logout\" class=\"inline-form\">\n"
               "<input type=\"hidden\" name=\"csrf\" value=\""
            << escaped_token
            << "\">\n"
               "<button type=\"submit\" class=\"button button-sm\">Sign out</button>\n"
               "</form>\n"
               "</nav>\n";
    }
    out << "</header>\n"
           "<section class=\"status-hero\">\n"
           "<div class=\"status-hero-top\">\n"
           "<div>\n"
           "<div class=\"eyebrow\">Service status</div>\n"
           "<h1>pinghq status</h1>\n"
           "<p class=\"status-hero-sub\">Live health of monitored services.</p>\n"
           "</div>\n"
           "<span class=\"badge badge-"
        << overall << "\"><span class=\"badge-dot\"></span>" << overall_label
        << "</span>\n"
           "</div>\n"
           "<p class=\"meta\">Generated at "
        << html_escape(generated_at) << " &middot; status: " << html_escape(overall)
        << "</p>\n"
           "<div class=\"status-summary\">\n"
           "<div class=\"status-summary-item\"><span class=\"metric-label\">Services</span>"
           "<span class=\"metric-value\">"
        << services.size()
        << "</span></div>\n"
           "<div class=\"status-summary-item\"><span class=\"metric-label\">Up</span>"
           "<span class=\"metric-value\">"
        << up_count
        << "</span></div>\n"
           "<div class=\"status-summary-item\"><span class=\"metric-label\">Down</span>"
           "<span class=\"metric-value\">"
        << down_count
        << "</span></div>\n"
           "<div class=\"status-summary-item\"><span class=\"metric-label\">Degraded</span>"
           "<span class=\"metric-value\">"
        << degraded_count
        << "</span></div>\n"
           "<div class=\"status-summary-item\"><span class=\"metric-label\">Incidents</span>"
           "<span class=\"metric-value\">"
        << open_incident_count
        << " open</span></div>\n"
           "</div>\n"
           "</section>\n";

    if (services.empty()) {
        out << "<div class=\"panel empty-state\"><h3>No services configured</h3>"
               "<p>Monitored services will appear here as soon as they are added.</p></div>\n";
    } else {
        out << "<section class=\"service-list\" aria-label=\"Services\">\n";
        for (auto const & svc : services) {
            auto const status_text = status_name(svc.status);
            out << "<article class=\"service-card service-card-" << status_text << "\">\n";
            out << "<div class=\"service-head\">\n"
                   "<div class=\"service-identity\">\n"
                   "<span class=\"badge badge-"
                << status_text << "\"><span class=\"badge-dot\"></span>" << status_text
                << "</span>\n"
                   "<div>\n"
                   "<h2 class=\"service-name\">"
                << html_escape(svc.name)
                << "</h2>\n"
                   "<div class=\"service-meta\">\n"
                   "<span class=\"tag tag-type\">"
                << type_name(svc.type) << "</span>\n";
            if (svc.is_in_maintenance) {
                out << "<span class=\"badge badge-maintenance\">maintenance</span>\n";
            }
            if (svc.is_flapping) {
                out << "<span class=\"flapping\">flapping</span>\n";
            }
            out << "</div>\n</div>\n</div>\n</div>\n";

            if (svc.is_flapping) {
                out << "<div class=\"flapping-detail\">Unstable: " << svc.flap_transition_count << " transitions since "
                    << (!svc.flap_started_at.has_value() ?
                            std::string("unknown") :
                            html_escape(std::string_view(svc.flap_started_at->data(), svc.flap_started_at->size())))
                    << "</div>\n";
            }

            out << "<div class=\"service-metrics\">\n"
                   "<div><span class=\"metric-label\">Last checked</span>"
                   "<span class=\"metric-value mono\">"
                << (!svc.last_checked.has_value() ?
                        "&mdash;" :
                        html_escape(std::string_view(svc.last_checked->data(), svc.last_checked->size())))
                << "</span></div>\n"
                   "<div><span class=\"metric-label\">Latency</span><span class=\"metric-value\">"
                << latency_string(svc.latency_ms)
                << " ms</span></div>\n"
                   "<div><span class=\"metric-label\">Tags</span><span class=\"metric-value\">";
            bool first_tag = true;
            for (auto const & tag : svc.tags) {
                if (!first_tag) {
                    out << ", ";
                }
                first_tag = false;
                out << html_escape(tag);
            }
            if (first_tag) {
                out << "&mdash;";
            }
            out << "</span></div>\n</div>\n";

            if (!svc.error_message.empty()) {
                out << "<p class=\"service-detail service-detail-error\">" << html_escape(svc.error_message)
                    << "</p>\n";
            }

            auto const open_it            = std::ranges::find_if(incidents, [&svc](IncidentSnapshot const & incident) {
                return incident.service_id == svc.id && incident.closed_at.empty();
            });
            IncidentSnapshot const * open = open_it != incidents.end() ? &*open_it : nullptr;
            if (open != nullptr || !csrf_token.empty()) {
                out << "<div class=\"incident-box\">\n";
                if (open != nullptr) {
                    out << "<div class=\"incident-head\"><span class=\"badge badge-warning\">"
                        << html_escape(open->status) << "</span><span class=\"metric-label\">Incident</span></div>\n";
                    out << "<p class=\"incident-desc\">" << html_escape(open->description) << "</p>\n";
                    if (!csrf_token.empty()) {
                        auto const id = html_escape(std::to_string(open->id));
                        out << "<form method=\"post\" action=\"/incident/close?id=" << id
                            << "\" class=\"incident-form\">\n"
                               "<input type=\"hidden\" name=\"id\" value=\""
                            << id
                            << "\">\n"
                               "<input type=\"hidden\" name=\"csrf\" value=\""
                            << escaped_token
                            << "\">\n"
                               "<button type=\"submit\" class=\"button button-sm\">Close incident</button>\n"
                               "</form>\n";
                    }
                }
                if (!csrf_token.empty()) {
                    out << "<form method=\"post\" action=\"/incident/create\" class=\"incident-form\">\n"
                           "<input type=\"hidden\" name=\"service_id\" value=\""
                        << html_escape(svc.id)
                        << "\">\n"
                           "<input type=\"hidden\" name=\"csrf\" value=\""
                        << escaped_token
                        << "\">\n"
                           "<select name=\"status\" aria-label=\"Incident status\">"
                           "<option value=\"down\">down</option>"
                           "<option value=\"maintenance\">maintenance</option>"
                           "</select>\n"
                           "<input type=\"text\" name=\"description\" value=\"\" "
                           "placeholder=\"Describe the incident\" aria-label=\"Incident description\">\n"
                           "<button type=\"submit\" class=\"button button-sm\">Open incident</button>\n"
                           "</form>\n";
                }
                out << "</div>\n";
            }
            out << "</article>\n";
        }
        out << "</section>\n";
    }

    out << "</div>\n";
    if (!csrf_token.empty()) {
        // Authenticated dashboard only: live updates via SSE. Events just
        // reload the page (debounced); the server-rendered table stays the
        // single source of truth. EventSource reconnects on its own.
        out << "<script nonce=\"" << kCspNoncePlaceholder
            << "\">\n"
               "(() => {\n"
               "  if (!window.EventSource) return;\n"
               "  let pending = null;\n"
               "  const reload = () => {\n"
               "    if (pending) return;\n"
               "    pending = setTimeout(() => window.location.reload(), 500);\n"
               "  };\n"
               "  const source = new EventSource('/api/v1/events');\n"
               "  ['status.updated', 'incident.created', 'incident.updated',\n"
               "   'incident.closed', 'config.updated'].forEach(\n"
               "    (name) => source.addEventListener(name, reload));\n"
               "})();\n"
               "</script>\n";
    }
    out << "</body>\n</html>\n";
    return out.str();
}

namespace
{
    // File reports are not sent with a CSP header, so the nonce attribute is
    // stripped instead of written out with a placeholder value.
    std::string without_csp_nonce(std::string html)
    {
        std::string const attr = " nonce=\"" + std::string(kCspNoncePlaceholder) + "\"";
        for (auto pos = html.find(attr); pos != std::string::npos; pos = html.find(attr, pos)) {
            html.erase(pos, attr.size());
        }
        return html;
    }
} // namespace

void StatusRenderer::write_reports(Storage const & storage, Config const & config) const
{
    write_file(report_path(config.data_dir, config.status_json_path), render_json(storage));
    write_file(report_path(config.data_dir, config.status_html_path), without_csp_nonce(render_html(storage)));
}
