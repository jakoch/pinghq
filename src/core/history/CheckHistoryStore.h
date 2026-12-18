// Copyright 2026 Jens A. Koch.
// SPDX-License-Identifier: MIT
// This file is part of jakoch/pinghq.

#pragma once

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <exception>
#include <filesystem>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "core/check/CheckResult.h"
#include "core/config/Config.h"
#include "core/config/Service.h"
#include "core/db/SqliteDb.h"

// One persisted check, as returned by the history query API.
struct HistoryRow
{
        std::string service_id;
        std::string checked_at; // UTC ISO-8601, 20 chars
        bool success = false;
        std::string status;
        int status_code   = 0;
        double latency_ms = 0.0;
        std::string error_message;
};

struct HistoryQuery
{
        std::string service_id; // empty = all services
        std::string from;       // empty = no lower bound
        std::string to;         // empty = no upper bound
        int limit = 100;        // clamped to 1..1000
};

// Runs a history query on any connection to a check_history database, so the
// web server can read it without owning a CheckHistoryStore.
std::vector<HistoryRow> query_history(SqliteDb& db, HistoryQuery const & filter);

// Append-only per-check history in a separate SQLite database. Independent of
// the live in-memory dashboard and incident history.
//
// append() is asynchronous: rows are buffered and committed in batches by one
// writer thread. Two distinct loss windows apply:
// - process crash: rows still buffered in memory are lost (a graceful shutdown
//   drains them);
// - power loss: with WAL + synchronous=NORMAL recent committed transactions can
//   be lost, though the database stays consistent.
// flush() waits until every row enqueued before the call is committed and
// rethrows a latched writer error.
//
// Destruction requires that no thread is inside or about to enter append(): the
// owner stops the producers first (as MonitorEngine does).
class CheckHistoryStore
{
    public:
        explicit CheckHistoryStore(std::filesystem::path const & db_path);
        ~CheckHistoryStore();

        CheckHistoryStore(CheckHistoryStore const &)            = delete;
        CheckHistoryStore& operator=(CheckHistoryStore const &) = delete;
        CheckHistoryStore(CheckHistoryStore&&)                  = delete;
        CheckHistoryStore& operator=(CheckHistoryStore&&)       = delete;

        void ensure_schema();

        // Append one completed check. Never throws to the caller.
        void append(std::string service_id, CheckResult const & result, ServiceStatus status);

        // Wait until every row enqueued before the call is committed, then
        // rethrow a latched writer error.
        void flush();

        // Bounded read API: filters by service and inclusive time range,
        // newest first. Values are bound; limit is clamped to 1..1000.
        std::vector<HistoryRow> query(HistoryQuery const & filter);

        void set_retention(HistoryConfig retention);

        // age purge then per-service cap; serialized; no-throw internally for callers.
        void cleanup();

        void start_periodic_cleanup();
        void stop_periodic_cleanup();

        // Escape hatch for tests and analytics. It bypasses the writer's
        // serialization: do not use it concurrently with append()/flush(); a
        // direct call can land inside the writer's open transaction.
        SqliteDb& db() noexcept
        {
            return db_;
        }

    private:
        struct PendingRow
        {
                std::uint64_t seq;
                std::string service_id;
                std::string checked_at; // captured at append() time
                CheckResult result;
                ServiceStatus status;
        };

        static constexpr std::size_t kBatchSize      = 128;
        static constexpr std::size_t kBufferCapacity = 4096;
        static constexpr std::chrono::milliseconds kBatchInterval{50};

        void writer_loop();
        void write_batch(std::vector<PendingRow> const & batch);
        void stop_writer();

        SqliteDb db_;
        HistoryConfig retention_;
        std::mutex cleanup_mutex_;
        std::deque<PendingRow> buffer_;
        std::mutex mutex_; // guards buffer_ and the writer state (tx_mutex_ is separate)
        std::condition_variable not_empty_;
        std::condition_variable not_full_;
        std::condition_variable drained_;
        std::uint64_t enqueued_seq_  = 0; // one per row
        std::uint64_t committed_seq_ = 0; // highest seq committed
        bool stopping_               = false;
        bool writer_started_         = false;
        std::exception_ptr writer_error_;
        std::mutex tx_mutex_; // serializes multi-statement use of db_
        std::thread writer_;
        std::atomic<bool> periodic_started_{false};
        std::atomic<bool> periodic_stop_{false};
        std::mutex periodic_mutex_;
        std::condition_variable periodic_cv_;
        std::thread periodic_thread_;
};
