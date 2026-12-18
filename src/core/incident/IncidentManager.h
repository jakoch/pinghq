// Copyright 2025-2026 Jens A. Koch.
// SPDX-License-Identifier: MIT
// This file is part of jakoch/pinghq.

#pragma once

#include <atomic>
#include <condition_variable>
#include <functional>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#include "core/config/Config.h"
#include "core/db/SqliteDb.h"
#include "core/storage/Storage.h"

// Plain, copyable view of one incident timeline event.
struct IncidentEvent
{
        int id          = 0;
        int incident_id = 0;
        std::string kind;
        std::string message;
        std::string created_at;
};

// Plain, copyable view of a persisted incident.
struct IncidentSnapshot
{
        int id = 0;
        std::string service_id;
        std::string status;
        std::string description;
        std::string opened_at;
        std::string closed_at; // empty while the incident is open
        std::vector<IncidentEvent> events;
};

class IncidentError : public std::runtime_error
{
    public:
        using std::runtime_error::runtime_error;
};

class IncidentManager
{
    public:
        explicit IncidentManager(SqliteDb& db, Storage& storage);
        ~IncidentManager();

        // Idempotent: creates the incidents table and the partial unique index.
        void ensure_schema();
        // Restore in-memory service overrides for incidents still open in the DB.
        void reapply_open_incidents();

        int create(std::string const & service_id, std::string const & status, std::string const & description);
        bool close(int id);

        // One incident + its events by id, or nullopt when no such incident exists.
        std::optional<IncidentSnapshot> get(int id) const;

        std::vector<IncidentSnapshot> list(bool open_only) const;

        // Update the stored description only. A nullopt description is a no-op.
        // When provided, it is trimmed; longer than kMaxDescriptionLength (2000)
        // throws IncidentError. Returns false when no such incident exists.
        // Never changes status/service_id/opened_at/closed_at or events; no reopening.
        bool update(int id, std::optional<std::string> const & description);

        // Append a timeline event to the service's open incident. Returns false
        // when no incident is open; rejects unknown kinds with IncidentError.
        bool append_event(std::string const & service_id, std::string const & kind, std::string const & message);

        // Optional observer for mutation events ("incident.created",
        // "incident.updated", "incident.closed"). Invoked after the change is
        // persisted and applied; may run on any thread calling a mutator.
        using EventSink = std::function<void(std::string_view, IncidentSnapshot const &)>;
        void set_event_sink(EventSink sink);

        // Rolling retention over closed incidents (open incidents never purged).
        void set_retention(IncidentRetention retention);
        // Age purge (closed_at < now - retention_days) then cap purge (oldest
        // closed beyond max_closed_incidents); cascade-deletes incident_events.
        // Serialized; safe to call concurrently with other incident operations.
        void cleanup();
        // Periodic trigger: cleanup() every retention.cleanup_interval_seconds
        // without requiring incident traffic. ensure_schema() starts it.
        void start_periodic_cleanup();
        void stop_periodic_cleanup();

    private:
        void emit(std::string_view event, int incident_id);

        SqliteDb& db_;
        Storage& storage_;
        EventSink event_sink_;
        IncidentRetention retention_;
        std::mutex cleanup_mutex_;
        // periodic trigger
        std::atomic<bool> periodic_started_{false};
        std::atomic<bool> periodic_stop_{false};
        std::mutex periodic_mutex_;
        std::condition_variable periodic_cv_;
        std::thread periodic_thread_;
};
