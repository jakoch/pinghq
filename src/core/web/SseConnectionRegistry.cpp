// Copyright 2026 Jens A. Koch.
// SPDX-License-Identifier: MIT
// This file is part of jakoch/pinghq.

#include "core/web/SseConnectionRegistry.h"

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <mutex>
#include <string>
#include <string_view>

#include <mongoose.h>

bool SseConnectionRegistry::register_connection(struct mg_connection* c, std::string_view client_ip)
{
    std::scoped_lock const lock(mutex_);

    // Already registered: nothing to do.
    if (std::ranges::any_of(connections_, [c](Connection const & conn) {
            return conn.conn == c;
        })) {
        return false;
    }
    if (connections_.size() >= kMaxGlobalConnections) {
        return false;
    }
    std::size_t const ip_count =
        static_cast<std::size_t>(std::ranges::count_if(connections_, [client_ip](Connection const & conn) {
            return conn.ip == client_ip;
        }));
    if (ip_count >= kMaxConnectionsPerIp) {
        return false;
    }

    connections_.push_back({.conn = c, .ip = std::string(client_ip), .connected_at = std::chrono::steady_clock::now()});
    return true;
}

void SseConnectionRegistry::unregister_connection(struct mg_connection* c)
{
    std::scoped_lock const lock(mutex_);

    auto const it = std::ranges::find_if(connections_, [c](Connection const & conn) {
        return conn.conn == c;
    });
    if (it != connections_.end()) {
        connections_.erase(it);
    }
}

std::string SseConnectionRegistry::format_event(std::string_view event_type, std::string const & json_payload)
{
    return "event: " + std::string(event_type) + "\ndata: " + json_payload + "\n\n";
}

void SseConnectionRegistry::broadcast(std::string_view event_type, std::string const & json_payload)
{
    std::scoped_lock const lock(mutex_);
    if (pending_frames_.size() >= kMaxPendingEvents) {
        pending_frames_.erase(pending_frames_.begin()); // drop oldest
    }
    pending_frames_.push_back(format_event(event_type, json_payload));
}

void SseConnectionRegistry::write_all_locked(std::string const & frame)
{
    for (auto const & connection : connections_) {
        struct mg_connection* conn = connection.conn;
        // A slow client must not grow the send buffer without bound: drain
        // and drop it instead (mongoose closes it after the buffer empties).
        if (conn->send.len > kMaxSendBuffer) {
            conn->is_draining = 1;
            continue;
        }
        mg_send(conn, frame.data(), frame.size());
    }
}

void SseConnectionRegistry::flush_pending()
{
    std::scoped_lock const lock(mutex_);
    for (auto const & frame : pending_frames_) {
        write_all_locked(frame);
    }
    pending_frames_.clear();
}

void SseConnectionRegistry::send_heartbeat()
{
    std::scoped_lock const lock(mutex_);
    write_all_locked(": ping\n\n");
}

std::size_t SseConnectionRegistry::connection_count() const
{
    std::scoped_lock const lock(mutex_);
    return connections_.size();
}

std::size_t SseConnectionRegistry::pending_event_count() const
{
    std::scoped_lock const lock(mutex_);
    return pending_frames_.size();
}
