// Copyright 2026 Jens A. Koch.
// SPDX-License-Identifier: MIT
// This file is part of jakoch/pinghq.

#pragma once

#include <chrono>
#include <cstddef>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

#include <mongoose.h>

// Tracks live Server-Sent Events connections. Only the mongoose poll thread
// may write to a connection; other threads queue events with broadcast() and
// the poll thread drains them in flush_pending()/send_heartbeat().
class SseConnectionRegistry
{
    public:
        struct Connection
        {
                struct mg_connection* conn;
                std::string ip;
                std::chrono::steady_clock::time_point connected_at;
        };

        SseConnectionRegistry()  = default;
        ~SseConnectionRegistry() = default;

        SseConnectionRegistry(SseConnectionRegistry const &)            = delete;
        SseConnectionRegistry& operator=(SseConnectionRegistry const &) = delete;
        SseConnectionRegistry(SseConnectionRegistry&&)                  = delete;
        SseConnectionRegistry& operator=(SseConnectionRegistry&&)       = delete;

        // Register a new connection; returns false if limits exceeded.
        bool register_connection(struct mg_connection* c, std::string_view client_ip);

        // Unregister on disconnect.
        void unregister_connection(struct mg_connection* c);

        // Thread-safe: queues an event; the poll thread writes it later.
        void broadcast(std::string_view event_type, std::string const & json_payload);

        // Poll thread only: write queued events to every connection.
        void flush_pending();

        // Poll thread only: send a heartbeat comment to all connections.
        void send_heartbeat();

        std::size_t connection_count() const;
        std::size_t pending_event_count() const;

        // Wire format of one event: "event: <type>\ndata: <json>\n\n".
        static std::string format_event(std::string_view event_type, std::string const & json_payload);

    private:
        static constexpr std::size_t kMaxConnectionsPerIp  = 100;
        static constexpr std::size_t kMaxGlobalConnections = 500;
        // Bounds for a stalled poll thread and for slow clients.
        static constexpr std::size_t kMaxPendingEvents = 1024;
        static constexpr std::size_t kMaxSendBuffer    = 1024 * 1024;

        // Caller holds mutex_.
        void write_all_locked(std::string const & frame);

        mutable std::mutex mutex_;
        std::vector<Connection> connections_;
        std::vector<std::string> pending_frames_;
};
