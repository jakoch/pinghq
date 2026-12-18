// Copyright 2026 Jens A. Koch.
// SPDX-License-Identifier: MIT
// This file is part of jakoch/pinghq.

#pragma once

#include <atomic>
#include <cstdint>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#include <mongoose.h>

// In-process HTTP listener on an ephemeral loopback port that records the body
// of every request. Alert tests point the webhook URL at it instead of stubbing
// an external binary on PATH.
class LocalHttpServer
{
    public:
        LocalHttpServer()
        {
            // mg_mgr_init/listen run on the calling thread on purpose: creating
            // the thread publishes the initialized manager, and afterwards only
            // mg_mgr_poll touches it.
            mg_mgr_init(&mgr_);
            mg_connection* const listener = mg_http_listen(&mgr_, "http://127.0.0.1:0", event_handler, this);
            if (listener == nullptr) {
                mg_mgr_free(&mgr_);
                throw std::runtime_error("cannot start the local HTTP server");
            }
            port_ = mg_ntohs(listener->loc.port);
            try {
                thread_ = std::thread([this] {
                    while (!stop_.load(std::memory_order_acquire)) {
                        mg_mgr_poll(&mgr_, 10);
                    }
                });
            } catch (...) {
                mg_mgr_free(&mgr_);
                throw;
            }
        }

        ~LocalHttpServer()
        {
            stop_.store(true, std::memory_order_release);
            if (thread_.joinable()) {
                thread_.join();
            }
            mg_mgr_free(&mgr_);
        }

        LocalHttpServer(LocalHttpServer const &)            = delete;
        LocalHttpServer& operator=(LocalHttpServer const &) = delete;

        std::string url() const
        {
            // port_ is immutable once the constructor returns.
            return "http://127.0.0.1:" + std::to_string(port_) + "/hook";
        }

        std::vector<std::string> bodies() const
        {
            std::scoped_lock const lock(mutex_);
            return bodies_;
        }

        // Host header value of every request, in arrival order.
        std::vector<std::string> hosts() const
        {
            std::scoped_lock const lock(mutex_);
            return hosts_;
        }

        // Status for the next reply only; it resets to 200 after each response.
        void respond(int status)
        {
            std::scoped_lock const lock(mutex_);
            next_status_ = status;
        }

        // Accept requests but never answer them, so the client runs into its
        // own deadline. The connection stays open until the client gives up.
        void hang()
        {
            std::scoped_lock const lock(mutex_);
            hang_ = true;
        }

    private:
        static void event_handler(mg_connection* c, int ev, void* ev_data)
        {
            auto* const server = static_cast<LocalHttpServer*>(c->fn_data);
            if (server == nullptr || ev != MG_EV_HTTP_MSG) {
                return;
            }
            auto* const message = static_cast<mg_http_message*>(ev_data);
            auto* const host    = mg_http_get_header(message, "Host");
            int status          = 0;
            bool never_reply    = false;
            {
                std::scoped_lock const lock(server->mutex_);
                if (message->body.len > 0) {
                    server->bodies_.emplace_back(message->body.buf, message->body.len);
                } else {
                    server->bodies_.emplace_back();
                }
                server->hosts_.emplace_back(host != nullptr ? std::string(host->buf, host->len) : std::string{});
                status               = server->next_status_;
                server->next_status_ = 200;
                never_reply          = server->hang_;
            }
            if (!never_reply) {
                mg_http_reply(c, status, "Content-Type: text/plain\r\n", "ok\n");
            }
        }

        mg_mgr mgr_{};
        std::atomic<bool> stop_{false};
        std::thread thread_;
        mutable std::mutex mutex_;
        std::vector<std::string> bodies_;
        std::vector<std::string> hosts_;
        bool hang_          = false;
        int next_status_    = 200;
        std::uint16_t port_ = 0;
};
