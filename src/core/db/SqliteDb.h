// Copyright 2025-2026 Jens A. Koch.
// SPDX-License-Identifier: MIT
// This file is part of jakoch/pinghq.

#pragma once

#include <filesystem>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

struct sqlite3;

// RAII wrapper around a single SQLite connection. All dynamic SQL values must
// be passed through `params` so they are bound instead of interpolated.
class SqliteDb
{
    public:
        // RAII write transaction: holds the connection lock for its lifetime so
        // no other statement on this connection can interleave, runs
        // BEGIN IMMEDIATE, and rolls back unless commit() was called.
        // While a Transaction is alive on a thread, that thread must not call
        // SqliteDb::exec/execute/query directly (same connection lock).
        class Transaction
        {
            public:
                explicit Transaction(SqliteDb& db);
                ~Transaction();

                Transaction(Transaction const &)            = delete;
                Transaction& operator=(Transaction const &) = delete;
                Transaction(Transaction&&)                  = delete;
                Transaction& operator=(Transaction&&)       = delete;

                void commit();
                // Run a statement with bound parameters; returns true when it completed.
                bool execute(std::string_view sql, std::vector<std::string> const & params);
                // Return all rows of a statement with bound parameters.
                std::vector<std::vector<std::string>> query(
                    std::string_view sql, std::vector<std::string> const & params);

            private:
                SqliteDb& db_;
                std::unique_lock<std::mutex> lock_;
                bool active_ = false;
        };

        explicit SqliteDb(std::filesystem::path const & path);
        ~SqliteDb();

        SqliteDb(SqliteDb const &)            = delete;
        SqliteDb& operator=(SqliteDb const &) = delete;
        SqliteDb(SqliteDb&&)                  = delete;
        SqliteDb& operator=(SqliteDb&&)       = delete;

        // Execute schema/DDL statements that do not return rows.
        void exec(std::string_view sql);
        // Run a statement with bound parameters; returns true when it completed.
        bool execute(std::string_view sql, std::vector<std::string> const & params);
        // Return all rows of a statement with bound parameters (all columns as text).
        std::vector<std::vector<std::string>> query(std::string_view sql, std::vector<std::string> const & params);

        bool open() const noexcept;

    private:
        // Locking is done by the caller (public methods or Transaction).
        void exec_locked(std::string_view sql);
        void execute_locked(std::string_view sql, std::vector<std::string> const & params);
        std::vector<std::vector<std::string>> query_locked(
            std::string_view sql, std::vector<std::string> const & params);

        sqlite3* db_ = nullptr;
        bool open_   = false;
        std::mutex mutex_;
};
