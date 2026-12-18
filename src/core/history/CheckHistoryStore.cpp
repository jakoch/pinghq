// Copyright 2026 Jens A. Koch.
// SPDX-License-Identifier: MIT
// This file is part of jakoch/pinghq.

#include "CheckHistoryStore.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdlib>
#include <ctime>
#include <exception>
#include <filesystem>
#include <iostream>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "core/check/CheckResult.h"
#include "core/config/Config.h"
#include "core/config/Service.h"

namespace
{

    std::string format_utc(std::time_t t)
    {
        std::tm utc{};
#ifdef _WIN32
        (void)gmtime_s(&utc, &t);
#else
        (void)gmtime_r(&t, &utc);
#endif
        std::array<char, 32> buffer{};
        (void)std::strftime(buffer.data(), buffer.size(), "%Y-%m-%dT%H:%M:%SZ", &utc);
        return {buffer.data()};
    }

    std::string utc_now()
    {
        return format_utc(std::chrono::system_clock::to_time_t(std::chrono::system_clock::now()));
    }

    std::string status_name(ServiceStatus status)
    {
        switch (status) {
        case ServiceStatus::Up:
            return "up";
        case ServiceStatus::Down:
            return "down";
        case ServiceStatus::Unknown:
            break;
        }
        return "unknown";
    }

} // namespace

CheckHistoryStore::CheckHistoryStore(std::filesystem::path const & db_path) : db_(db_path)
{
    db_.exec("PRAGMA journal_mode=WAL");
    auto const mode = db_.query("PRAGMA journal_mode", {});
    bool const wal  = !mode.empty() && !mode.at(0).empty() && mode.at(0).at(0) == "wal";
    if (wal) {
        db_.exec("PRAGMA synchronous=NORMAL");
    } else {
        std::cerr << "pinghq: check history could not enable WAL, keeping synchronous=FULL\n";
    }
}

CheckHistoryStore::~CheckHistoryStore()
{
    stop_periodic_cleanup();
    stop_writer();
}

void CheckHistoryStore::ensure_schema()
{
    db_.exec(
        "CREATE TABLE IF NOT EXISTS check_results ("
        "id INTEGER PRIMARY KEY AUTOINCREMENT,"
        "service_id TEXT NOT NULL,"
        "checked_at TEXT NOT NULL,"
        "success INTEGER NOT NULL,"
        "status TEXT NOT NULL,"
        "status_code INTEGER NOT NULL,"
        "latency_ms REAL NOT NULL,"
        "error_message TEXT NOT NULL DEFAULT ''"
        ")");
    db_.exec("CREATE INDEX IF NOT EXISTS check_results_by_service ON check_results(service_id, checked_at, id)");
    db_.exec("CREATE INDEX IF NOT EXISTS check_results_by_time ON check_results(checked_at, id)");
    cleanup();
    start_periodic_cleanup();

    std::scoped_lock const lock(mutex_);
    if (!writer_started_) {
        // Construct first: if thread creation throws, the store must not claim
        // a running writer (append()/flush() would wait forever).
        writer_         = std::thread(&CheckHistoryStore::writer_loop, this);
        writer_started_ = true;
    }
}

void CheckHistoryStore::append(std::string service_id, CheckResult const & result, ServiceStatus status)
{
    try {
        std::string const checked_at = utc_now();
        std::unique_lock<std::mutex> lock(mutex_);
        if (!writer_started_) {
            return;
        }
        while (!stopping_ && buffer_.size() >= kBufferCapacity) {
            not_full_.wait(lock);
        }
        if (stopping_) {
            return;
        }
        // Publish the sequence only after the row is buffered: if push_back
        // throws, a gap would make flush() wait forever.
        std::uint64_t const seq = enqueued_seq_ + 1;
        PendingRow row;
        row.seq        = seq;
        row.service_id = std::move(service_id);
        row.checked_at = checked_at;
        row.result     = result;
        row.status     = status;
        buffer_.push_back(std::move(row));
        enqueued_seq_ = seq;
        not_empty_.notify_one();
    } catch (...) {
        // a history hiccup must not kill checks or the engine
    }
}

void CheckHistoryStore::flush()
{
    std::unique_lock<std::mutex> lock(mutex_);
    std::uint64_t const target = enqueued_seq_;
    drained_.wait(lock, [this, target] {
        return committed_seq_ >= target || stopping_;
    });
    if (writer_error_) {
        std::rethrow_exception(writer_error_);
    }
}

void CheckHistoryStore::writer_loop()
{
    std::unique_lock<std::mutex> lock(mutex_);
    while (true) {
        not_empty_.wait(lock, [this] {
            return stopping_ || !buffer_.empty();
        });
        if (buffer_.empty()) {
            break; // stopping_ is set here
        }
        auto const deadline = std::chrono::steady_clock::now() + kBatchInterval;
        not_empty_.wait_until(lock, deadline, [this] {
            return stopping_ || buffer_.size() >= kBatchSize;
        });

        std::vector<PendingRow> batch;
        try {
            // Extraction can throw (e.g. bad_alloc): it must take the same
            // latch-and-stop path as a failed write, never terminate the writer
            // thread. Rows already moved out are lost; flush() reports the error.
            batch.reserve(std::min(kBatchSize, buffer_.size()));
            while (!buffer_.empty() && batch.size() < kBatchSize) {
                batch.push_back(std::move(buffer_.front()));
                buffer_.pop_front();
            }
            not_full_.notify_all();
            lock.unlock();
            write_batch(batch);
        } catch (...) {
            auto const error = std::current_exception();
            if (!lock.owns_lock()) {
                lock.lock();
            }
            writer_error_ = error;
            stopping_     = true;
            not_empty_.notify_all();
            not_full_.notify_all();
            drained_.notify_all();
            lock.unlock();
            try {
                std::rethrow_exception(error);
            } catch (std::exception const & e) {
                std::cerr << "pinghq: check history writer failed: " << e.what() << '\n';
            } catch (...) {
                std::cerr << "pinghq: check history writer failed\n";
            }
            return;
        }

        lock.lock();
        committed_seq_ = batch.back().seq;
        drained_.notify_all();
    }
}

void CheckHistoryStore::write_batch(std::vector<PendingRow> const & batch)
{
    std::scoped_lock const lock(tx_mutex_);
    db_.exec("BEGIN IMMEDIATE");
    try {
        for (auto const & row : batch) {
            db_.execute(
                "INSERT INTO check_results "
                "(service_id, checked_at, success, status, status_code, latency_ms, error_message) "
                "VALUES (?, ?, ?, ?, ?, ?, ?)",
                {row.service_id,
                 row.checked_at,
                 row.result.success ? "1" : "0",
                 status_name(row.status),
                 std::to_string(row.result.status_code),
                 std::to_string(row.result.latency_ms),
                 row.result.error_message});
        }
        db_.exec("COMMIT");
    } catch (...) {
        try {
            db_.exec("ROLLBACK");
        } catch (...) {
        }
        throw;
    }
}

void CheckHistoryStore::stop_writer()
{
    std::unique_lock<std::mutex> lock(mutex_);
    if (!writer_started_) {
        return;
    }
    stopping_ = true;
    not_empty_.notify_all();
    not_full_.notify_all();
    drained_.notify_all();
    // Join without holding the state mutex: the writer needs it to finish.
    lock.unlock();
    if (writer_.joinable()) {
        writer_.join();
    }
    lock.lock();
    writer_started_ = false;
}

std::vector<HistoryRow> query_history(SqliteDb& db, HistoryQuery const & filter)
{
    std::string sql =
        "SELECT service_id, checked_at, success, status, status_code, latency_ms, error_message "
        "FROM check_results WHERE 1=1";
    std::vector<std::string> params;
    if (!filter.service_id.empty()) {
        sql += " AND service_id = ?";
        params.push_back(filter.service_id);
    }
    if (!filter.from.empty()) {
        sql += " AND checked_at >= ?";
        params.push_back(filter.from);
    }
    if (!filter.to.empty()) {
        sql += " AND checked_at <= ?";
        params.push_back(filter.to);
    }
    int const limit = std::clamp(filter.limit, 1, 1000);
    sql += " ORDER BY checked_at DESC, id DESC LIMIT ?";
    params.push_back(std::to_string(limit));

    std::vector<HistoryRow> rows;
    for (auto const & row : db.query(sql, params)) {
        if (row.size() < 7) {
            continue;
        }
        HistoryRow entry;
        entry.service_id    = row.at(0);
        entry.checked_at    = row.at(1);
        entry.success       = row.at(2) == "1";
        entry.status        = row.at(3);
        entry.status_code   = static_cast<int>(std::strtol(row.at(4).c_str(), nullptr, 10));
        entry.latency_ms    = std::strtod(row.at(5).c_str(), nullptr);
        entry.error_message = row.at(6);
        rows.push_back(std::move(entry));
    }
    return rows;
}

std::vector<HistoryRow> CheckHistoryStore::query(HistoryQuery const & filter)
{
    std::scoped_lock const lock(tx_mutex_);
    return query_history(db_, filter);
}

void CheckHistoryStore::set_retention(HistoryConfig retention)
{
    std::scoped_lock const lock(cleanup_mutex_);
    retention_ = retention;
}

void CheckHistoryStore::cleanup()
{
    // Lock order: cleanup_mutex_ -> tx_mutex_ -> SqliteDb's per-call mutex.
    std::scoped_lock const cleanup_lock(cleanup_mutex_);
    std::scoped_lock const tx_lock(tx_mutex_);
    try {
        if (retention_.check_history_retention_days > 0) {
            auto const cutoff_seconds = std::chrono::seconds(86400LL * retention_.check_history_retention_days);
            auto const cutoff =
                format_utc(std::chrono::system_clock::to_time_t(std::chrono::system_clock::now() - cutoff_seconds));
            db_.execute("DELETE FROM check_results WHERE checked_at < ?", {cutoff});
        }
        if (retention_.max_check_results > 0) {
            // per-service cap, keep newest by checked_at,id; bound parameter
            db_.execute(
                "DELETE FROM check_results WHERE id IN ("
                "SELECT id FROM (SELECT id, ROW_NUMBER() OVER ("
                "PARTITION BY service_id ORDER BY checked_at DESC, id DESC) rn "
                "FROM check_results) WHERE rn > CAST(? AS INTEGER))",
                {std::to_string(retention_.max_check_results)});
        }
        // PASSIVE never blocks; keeps a long-lived reader from growing the WAL.
        db_.exec("PRAGMA wal_checkpoint(PASSIVE)");
    } catch (...) {
    }
}

void CheckHistoryStore::start_periodic_cleanup()
{
    bool expected = false;
    if (!periodic_started_.compare_exchange_strong(expected, true)) {
        return;
    }
    periodic_stop_.store(false, std::memory_order_release);
    int interval = 3600;
    {
        std::scoped_lock const lock(cleanup_mutex_);
        interval = retention_.cleanup_interval_seconds > 0 ? retention_.cleanup_interval_seconds : 3600;
    }
    periodic_thread_ = std::thread([this, interval] {
        std::unique_lock<std::mutex> lock(periodic_mutex_);
        while (!periodic_stop_.load(std::memory_order_acquire)) {
            bool const stop = periodic_cv_.wait_for(lock, std::chrono::seconds(interval), [this] {
                return periodic_stop_.load(std::memory_order_acquire);
            });
            if (stop || periodic_stop_.load(std::memory_order_acquire)) {
                break;
            }
            lock.unlock();
            cleanup();
            lock.lock();
        }
    });
}

void CheckHistoryStore::stop_periodic_cleanup()
{
    periodic_stop_.store(true, std::memory_order_release);
    {
        std::scoped_lock const lock(periodic_mutex_);
    }
    periodic_cv_.notify_all();
    if (periodic_thread_.joinable()) {
        periodic_thread_.join();
    }
    periodic_started_.store(false, std::memory_order_release);
}
