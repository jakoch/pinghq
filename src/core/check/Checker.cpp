// Copyright 2025-2026 Jens A. Koch.
// SPDX-License-Identifier: MIT
// This file is part of jakoch/pinghq.

#include "core/check/Checker.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <limits>
#include <ratio>
#include <string>
#include <vector>

#include <mongoose.h>

#include "core/check/CheckResult.h"
#include "core/check/Ping.h"
#include "core/config/Service.h"
#include "core/os/Process.h"

namespace
{

    // Outcome of an in-flight mongoose connection. mongoose calls the event
    // handler synchronously from mg_mgr_poll(), so no synchronisation is needed.
    struct CheckState
    {
            bool done    = false;
            bool success = false;
            std::string error_message;
            int status_code = 0;

            // Request data captured before connecting; consumed on MG_EV_CONNECT.
            std::string method;
            std::string uri;
            std::string host;
            std::vector<int> expected_status_codes;
    };

    double elapsed_ms(std::chrono::steady_clock::time_point start)
    {
        return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
    }

    bool status_is_expected(int status_code, std::vector<int> const & expected)
    {
        if (expected.empty()) {
            return status_code >= 200 && status_code <= 399;
        }
        return std::ranges::find(expected, status_code) != expected.end();
    }

    // mongoose derives the connection port from the URL only. A positive service
    // `port` overrides the URL's port, so build an explicit URL for that case.
    std::string http_url(Service const & service)
    {
        if (service.port <= 0) {
            return service.target;
        }

        const struct mg_str host = mg_url_host(service.target.c_str());
        if (host.buf == nullptr || host.len == 0) {
            return service.target;
        }
        char const * uri = mg_url_uri(service.target.c_str());
        std::string path = (uri != nullptr && *uri != '\0') ? uri : "/";
        if (path.front() != '/') {
            path.insert(path.begin(), '/');
        }

        char const * scheme = mg_url_is_ssl(service.target.c_str()) ? "https://" : "http://";
        return std::string(scheme) + std::string(host.buf, host.len) + ":" + std::to_string(service.port) + path;
    }

    void finish_http(CheckState* state, int status_code, struct mg_connection* c)
    {
        if (state->done) {
            return;
        }
        state->status_code = status_code;
        state->success     = status_is_expected(status_code, state->expected_status_codes);
        if (!state->success) {
            state->error_message = "unexpected HTTP status code: " + std::to_string(status_code);
        }
        state->done   = true;
        c->is_closing = 1;
    }

    void http_event(struct mg_connection* c, int ev, void* ev_data)
    {
        auto* state = static_cast<CheckState*>(c->fn_data);

        switch (ev) {
        case MG_EV_CONNECT: {
            std::string const request = state->method + " " + state->uri + " HTTP/1.1\r\nHost: " + state->host +
                                        "\r\nConnection: close\r\n\r\n";
            (void)mg_send(c, request.data(), request.size());
            break;
        }
        case MG_EV_HTTP_MSG: {
            auto* hm = static_cast<struct mg_http_message*>(ev_data);
            finish_http(state, mg_http_status(hm), c);
            break;
        }
        case MG_EV_READ: {
            // Fallback for responses mongoose does not surface as MG_EV_HTTP_MSG
            // (for example a bodyless response closed by the peer).
            if (state->done) {
                break;
            }
            struct mg_http_message hm{};
            std::string received(static_cast<std::size_t>(c->recv.len), '\0');
            if (!received.empty()) {
                std::memcpy(received.data(), c->recv.buf, received.size());
            }
            int const parsed = mg_http_parse(received.data(), received.size(), &hm);
            if (parsed > 0) {
                finish_http(state, mg_http_status(&hm), c);
            }
            break;
        }
        case MG_EV_ERROR:
            if (!state->done) {
                char const * message = static_cast<char const *>(ev_data);
                state->error_message = (message != nullptr) ? message : "HTTP connection error";
                state->done          = true;
            }
            break;
        case MG_EV_CLOSE:
            if (!state->done) {
                state->error_message = "connection closed before a complete HTTP response";
                state->done          = true;
            }
            break;
        default:
            break;
        }
    }

    // cppcheck-suppress constParameterCallback
    // mongoose's event callback signature requires a non-const void* payload.
    void tcp_event(struct mg_connection* c, int ev, void* ev_data)
    {
        auto* state = static_cast<CheckState*>(c->fn_data);

        switch (ev) {
        case MG_EV_CONNECT:
            if (!state->done) {
                state->success = true;
                state->done    = true;
                c->is_closing  = 1;
            }
            break;
        case MG_EV_ERROR:
            if (!state->done) {
                char const * message = static_cast<char const *>(ev_data);
                state->error_message = (message != nullptr) ? message : "TCP connection error";
                state->done          = true;
            }
            break;
        case MG_EV_CLOSE:
            if (!state->done) {
                state->error_message = "connection closed before connect";
                state->done          = true;
            }
            break;
        default:
            break;
        }
    }

    CheckResult run_mongoose_check(Service const & service, bool http)
    {
        CheckState state;
        state.expected_status_codes = service.expected_status_codes;

        if (http) {
            state.method = service.method.empty() ? "GET" : service.method;
            std::ranges::transform(state.method, state.method.begin(), [](unsigned char ch) {
                return static_cast<char>(std::toupper(ch));
            });

            const struct mg_str host = mg_url_host(service.target.c_str());
            if (host.len > 0 && host.buf != nullptr) {
                state.host.assign(host.buf, host.len);
                if (service.port > 0) {
                    state.host += ":" + std::to_string(service.port);
                }
            }
            char const * uri = mg_url_uri(service.target.c_str());
            state.uri        = (uri != nullptr && *uri != '\0') ? uri : "/";
        }

        auto const start = std::chrono::steady_clock::now();
        std::chrono::milliseconds const timeout(static_cast<std::int64_t>(std::max(service.timeout, 0)) * 1000LL);
        auto const deadline = start + timeout;

        struct mg_mgr mgr{};
        mg_mgr_init(&mgr);

        std::string const url =
            http ? http_url(service) : "tcp://" + service.target + ":" + std::to_string(service.port);
        struct mg_connection const * const c = http ? mg_http_connect(&mgr, url.c_str(), http_event, &state) :
                                                      mg_connect(&mgr, url.c_str(), tcp_event, &state);

        if (c == nullptr) {
            state.error_message = http ? "cannot create HTTP connection" : "cannot create TCP connection";
            state.done          = true;
        }

        while (!state.done) {
            auto const remaining =
                std::chrono::duration_cast<std::chrono::milliseconds>(deadline - std::chrono::steady_clock::now());
            if (remaining.count() <= 0) {
                break;
            }
            // mg_mgr_poll() takes an int; a negative value means "wait forever" on
            // POSIX, so clamp the remaining budget into the representable range.
            auto const max_poll_ms = static_cast<std::chrono::milliseconds::rep>(std::numeric_limits<int>::max());
            auto const budget      = std::min(remaining.count(), max_poll_ms);
            mg_mgr_poll(&mgr, static_cast<int>(budget));
        }

        if (!state.done) {
            state.error_message = "check timed out after " + std::to_string(timeout.count()) + " ms";
            state.done          = true;
        }

        // Always tear down the event loop before returning, including on timeout.
        mg_mgr_free(&mgr);

        CheckResult result;
        result.success       = state.success;
        result.status_code   = state.status_code;
        result.error_message = state.success ? std::string() : state.error_message;
        result.latency_ms    = elapsed_ms(start);
        return result;
    }

} // namespace

CheckResult check_http(Service const & service)
{
    return run_mongoose_check(service, true);
}

CheckResult check_tcp(Service const & service)
{
    return run_mongoose_check(service, false);
}

CheckResult check_icmp(Service const & service)
{
    CheckResult result;
    if (service.target.empty() || service.target.size() > 253) {
        result.error_message = "ICMP check failed: invalid target";
        return result;
    }
    auto const timeout    = std::chrono::milliseconds(std::max(service.timeout, 0)) * 1000;
    auto const start      = std::chrono::steady_clock::now();
    PingResult const ping = ping_host(service.target, timeout);
    result.success        = ping.reachable;
    // On success report the ICMP round-trip time; on failure report the elapsed
    // wall time, like the old subprocess-based check did.
    result.latency_ms =
        ping.reachable ? std::chrono::duration<double, std::milli>(ping.rtt).count() : elapsed_ms(start);
    if (!ping.reachable) {
        result.error_message = "ICMP check failed: " + ping.error_message;
    }
    return result;
}

CheckResult check_custom(Service const & service)
{
    // CUSTOM checks cannot be cancelled portably: the shell blocks until the
    // spawned command returns, so the configured timeout is NOT enforced.
    // Custom commands are expected to be short-lived.
    auto const start             = std::chrono::steady_clock::now();
    ProcessResult const executed = run_shell(service.target);

    CheckResult result;
    result.success = executed.started && executed.exit_code == 0;
    if (!result.success) {
        result.error_message =
            executed.started ? "CUSTOM check failed: command exited with code " + std::to_string(executed.exit_code) :
                               "CUSTOM check failed: could not start the shell";
    }
    result.latency_ms = elapsed_ms(start);
    return result;
}

CheckResult run_check(Service const & service)
{
    switch (service.type) {
    case CheckType::Http:
        return check_http(service);
    case CheckType::Tcp:
        return check_tcp(service);
    case CheckType::Icmp:
        return check_icmp(service);
    case CheckType::Custom:
        return check_custom(service);
    default: {
        CheckResult result;
        result.error_message = "unsupported check type";
        return result;
    }
    }
}
