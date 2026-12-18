// Copyright 2025-2026 Jens A. Koch.
// SPDX-License-Identifier: MIT
// This file is part of jakoch/pinghq.

#pragma once

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include <mongoose.h>

#include "core/analytics/Analytics.h"
#include "core/auth/AuthManager.h"
#include "core/config/Config.h"
#include "core/db/SqliteDb.h"
#include "core/history/CheckHistoryStore.h"
#include "core/incident/IncidentManager.h"
#include "core/status/StatusRenderer.h"
#include "core/storage/Storage.h"
#include "core/web/SseConnectionRegistry.h"

// FormParams is a type alias for form parameter maps
using FormParams = std::map<std::string, std::string>;

// Short-lived, single-use state for an OIDC authorization request.
struct OidcFlowState
{
        std::string code_verifier;
        std::string nonce;
        std::string provider_name;
        std::string redirect_uri;
        std::chrono::steady_clock::time_point created_at;
};

// Result of an OIDC operation performed off the mongoose poll thread.
struct OidcJobResult
{
        int status = 0;
        std::string headers;
        std::string body;
};

// Embedded read-only HTTP server. Owns one mongoose manager and polls it on a
// dedicated thread; the engine-owned Storage outlives the server.
class WebServer
{
    public:
        explicit WebServer(Storage& storage);
        ~WebServer();

        WebServer(WebServer const &)            = delete;
        WebServer& operator=(WebServer const &) = delete;
        WebServer(WebServer&&)                  = delete;
        WebServer& operator=(WebServer&&)       = delete;

        void start(Config const & config);
        void stop();
        uint16_t port() const noexcept;

        // Engine-to-server hook: append a flap event to an open incident.
        // Internal; no session required; never throws to the caller.
        void record_flap_event(std::string const & service_id, std::string const & kind, std::string const & message);

    private:
        static void event_handler(struct mg_connection* c, int ev, void* ev_data);
        // Appends the startup-built security/CORS headers to every reply.
        void send_reply(struct mg_connection*, int status, std::string const & headers, std::string_view body) const;
        // One HTML reply: a fresh CSP nonce authorizes the page's inline
        // style/script elements (placeholders in the document are replaced),
        // and shared utility styles plus the confirm-handler script are
        // injected. `extra_headers` carries Set-Cookie and similar.
        void send_html(
            struct mg_connection*, int status, std::string html, std::string const & extra_headers = {}) const;
        void handle_request(struct mg_connection* c, struct mg_http_message* hm);
        // Routed request body, invoked only from handle_request's exception guard.
        void dispatch_request(struct mg_connection* c, struct mg_http_message* hm);
        // POST-only legacy form handling, split out to keep dispatch_request within
        // the readability-function-size threshold. `path` has no query string.
        void handle_post(
            struct mg_connection* c, struct mg_http_message* hm, std::string_view method, std::string_view path);
        // Versioned JSON API (/api/v1/*); routed before legacy handling. Purely
        // additive; legacy routes are unchanged. `path` has no query string.
        void dispatch_v1(
            struct mg_connection* c, struct mg_http_message* hm, std::string_view method, std::string_view path);
        // Returns the session's CSRF token and cookie token when a live session is
        // present, plus the user id and role when requested.
        bool session_for(
            struct mg_http_message* hm,
            std::string& csrf_out,
            std::string& token_out,
            int* user_id_out      = nullptr,
            std::string* role_out = nullptr);
        // Role gate for authenticated admin-area requests.
        static bool role_allows(std::string_view role, std::string_view minimum);
        // Step-up gate: true when the session re-verified its password within
        // the TTL; otherwise sends the re-verify form (403) and returns false.
        bool require_recent_auth(
            struct mg_connection* c,
            struct mg_http_message* hm,
            std::string const & csrf,
            std::string const & token,
            int user_id,
            std::string_view next = "/admin/config");

        // Redirect URI sent to the OIDC provider (explicit external base URL
        // wins so the flow works behind a reverse proxy).
        std::string oidc_redirect_uri(struct mg_connection const * c, struct mg_http_message* hm) const;
        // Removes expired single-use OIDC states; caller holds oidc_state_mutex_.
        void purge_oidc_states();

        // OIDC discovery/token/JWKS calls block, so they run on a small worker
        // pool instead of the mongoose poll thread. The worker wakes the
        // originating connection (MG_EV_WAKEUP) with the job id once the reply
        // is ready; the poll thread then writes it with handle_oidc_result().
        using OidcJob = std::function<OidcJobResult()>;
        void post_oidc_job(struct mg_connection* c, OidcJob job);
        void oidc_worker_loop();
        void handle_oidc_result(struct mg_connection* c);
        void finish_oidc_job(struct mg_connection* c, uint64_t job_id);
        // Job bodies; they run on a worker thread and must not touch `c` or
        // `config_` (both may change concurrently), so everything they need is
        // passed by value.
        OidcJobResult oidc_start_job(OidcProvider const & provider, std::string const & redirect_uri);
        OidcJobResult oidc_callback_job(
            OidcProvider const & provider, OidcFlowState const & flow, std::string const & code, bool secure_cookies);

        // Auth gate for config routes: validates session, checks must_change_password.
        // Sets csrf_out to the session CSRF token on success.
        bool require_admin_config(struct mg_connection* c, struct mg_http_message* hm, std::string& csrf_out);

        // Atomically writes config to disk: temp file + fsync + backup + atomic
        // rename. Broadcasts config.updated with the section name.
        bool write_config_atomic(
            Config const & new_config, std::string_view section = "config", bool requires_restart = false);

        // Shared form rendering for config sections.
        std::string render_config_form(
            std::string_view section,
            FormParams const & values,
            std::string_view error_field,
            std::string_view error_message,
            std::string_view csrf);

        // Renders the config dashboard page.
        std::string render_config_dashboard(std::string_view csrf);

        // Renders the services list page.
        std::string render_services_list(std::string_view csrf);

        // Renders the OIDC/GitHub identity allowlist page.
        std::string render_identities_page(std::string_view csrf, std::string_view error = {});
        // Renders the user management page (admin only).
        std::string render_users_page(std::string_view csrf, std::string_view error = {}, std::string_view notice = {});

        // Check history is read through the web server's own connection to
        // check_history.db (the monitor owns the writer).
        bool history_available();
        std::vector<HistoryRow> history_rows(HistoryQuery const & filter);
        // Renders the history page with per-service sparklines and recent checks.
        std::string render_history_page(std::string_view csrf);
        // Renders the analytics page (incident + check KPIs for one window).
        std::string render_analytics_page(AnalyticsReport const & report, std::string_view csrf);
        // (id, name) of every configured service, for the analytics module.
        std::vector<std::pair<std::string, std::string>> service_pairs() const;

        // Renders the service form (new or edit).
        std::string render_service_form(
            FormParams const & values,
            std::string_view error_field,
            std::string_view error_message,
            std::string_view csrf,
            bool is_edit,
            std::string_view service_id);

        Storage& storage_;
        StatusRenderer renderer_;
        Config config_{};
        std::string extra_headers_;
        struct mg_mgr mgr_{};
        std::optional<SqliteDb> db_;
        std::optional<SqliteDb> history_db_;
        std::optional<AuthManager> auth_;
        std::optional<IncidentManager> incidents_;
        SseConnectionRegistry sse_registry_;
        std::thread thread_;
        std::atomic<bool> stop_{false};
        std::atomic<uint16_t> port_{0};
        bool running_ = false;
        std::mutex config_write_mutex_;
        std::filesystem::path config_path_;
        std::mutex oidc_state_mutex_;
        std::map<std::string, OidcFlowState> oidc_states_;
        struct OidcPendingJob
        {
                uint64_t conn_id = 0;
                OidcJob job;
        };
        struct OidcPendingResult
        {
                OidcJobResult result;
                std::chrono::steady_clock::time_point created_at;
        };
        std::mutex oidc_job_mutex_;
        std::condition_variable oidc_job_cv_;
        std::map<uint64_t, OidcPendingJob> oidc_tasks_;
        std::map<uint64_t, OidcPendingResult> oidc_results_;
        std::vector<std::thread> oidc_workers_;
        uint64_t oidc_job_serial_ = 0;
};
