// Copyright 2026 Jens A. Koch.
// SPDX-License-Identifier: MIT
// This file is part of jakoch/pinghq.

#include "core/web/HealthProbe.h"

#include <chrono>
#include <cstdint>
#include <string>

#include <mongoose.h>

namespace
{

    struct ProbeContext
    {
            std::string request;
            bool done  = false;
            bool ok    = false;
            int status = 0;
    };

    void probe_event(mg_connection* c, int ev, void* ev_data)
    {
        auto* const ctx = static_cast<ProbeContext*>(c->fn_data);
        if (ctx == nullptr) {
            return;
        }
        switch (ev) {
        case MG_EV_CONNECT: {
            // The connection is established: send the request captured before
            // mg_http_connect(), so the URL is parsed exactly once.
            (void)mg_send(c, ctx->request.data(), ctx->request.size());
            break;
        }
        case MG_EV_HTTP_MSG: {
            auto* const message = static_cast<mg_http_message*>(ev_data);
            ctx->status         = mg_http_status(message);
            ctx->ok             = ctx->status >= 200 && ctx->status < 300;
            ctx->done           = true;
            break;
        }
        case MG_EV_ERROR:
        case MG_EV_CLOSE:
            // A refused connection reports an error, a peer that closes without
            // answering reports a close: both end the wait without success.
            ctx->done = true;
            break;
        default:
            break;
        }
    }

} // namespace

bool probe_http_ok(std::string const & url, std::chrono::milliseconds timeout)
{
    if (url.empty()) {
        return false;
    }

    // Mongoose logs to stderr at debug level by default. The healthcheck is read
    // by the container runtime, so the probe keeps the output to the caller's
    // single diagnostic line and restores the previous level afterwards.
    int const previous_log_level = mg_log_level;
    mg_log_set(MG_LL_NONE);

    mg_mgr mgr{};
    mg_mgr_init(&mgr);

    ProbeContext ctx;
    auto const host_str = mg_url_host(url.c_str());
    std::string authority(host_str.buf, host_str.len);
    // The Host header carries the URI authority: an explicit port is kept unless
    // it is the scheme default (80 for http, 443 for https), which is omitted.
    auto const port         = static_cast<std::uint16_t>(mg_url_port(url.c_str()));
    auto const default_port = static_cast<std::uint16_t>(mg_url_is_ssl(url.c_str()) ? 443 : 80);
    if (port != 0 && port != default_port) {
        authority += ":" + std::to_string(port);
    }
    ctx.request = "GET " + std::string(mg_url_uri(url.c_str())) +
                  " HTTP/1.1\r\n"
                  "Host: " +
                  authority +
                  "\r\n"
                  "Connection: close\r\n"
                  "User-Agent: pinghq-healthcheck\r\n\r\n";

    bool const connected = mg_http_connect(&mgr, url.c_str(), probe_event, &ctx) != nullptr;
    if (connected) {
        auto const deadline = std::chrono::steady_clock::now() + timeout;
        while (!ctx.done && std::chrono::steady_clock::now() < deadline) {
            mg_mgr_poll(&mgr, 10);
        }
    }
    mg_mgr_free(&mgr);
    mg_log_set(previous_log_level);
    return connected && ctx.ok;
}
