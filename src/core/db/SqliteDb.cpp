// Copyright 2025-2026 Jens A. Koch.
// SPDX-License-Identifier: MIT
// This file is part of jakoch/pinghq.

#include "SqliteDb.h"

#include <cstddef>
#include <cstring>
#include <filesystem>
#include <mutex>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include <sqlite3.h>

namespace
{

    [[noreturn]] void fail(sqlite3* db, std::string const & context)
    {
        char const * message = db != nullptr ? sqlite3_errmsg(db) : "no SQLite connection";
        throw std::runtime_error(context + ": " + (message != nullptr ? message : "unknown error"));
    }

    // Restrict a newly created database file to its owner. On Windows the file
    // ACLs are left to the platform defaults.
    bool restrict_permissions(std::filesystem::path const & path)
    {
#ifndef _WIN32
        std::error_code ec;
        std::filesystem::permissions(
            path,
            std::filesystem::perms::owner_read | std::filesystem::perms::owner_write,
            std::filesystem::perm_options::replace,
            ec);
        return !ec;
#else
        (void)path;
        return true;
#endif
    }

    class Statement
    {
        public:
            Statement(sqlite3* db, std::string_view sql) : db_(db)
            {
                std::string const text(sql);
                if (sqlite3_prepare_v2(db_, text.c_str(), -1, &stmt_, nullptr) != SQLITE_OK) {
                    fail(db_, "sqlite prepare");
                }
            }

            ~Statement()
            {
                if (stmt_ != nullptr) {
                    sqlite3_finalize(stmt_);
                }
            }

            Statement(Statement const &)            = delete;
            Statement& operator=(Statement const &) = delete;
            Statement(Statement&&)                  = delete;
            Statement& operator=(Statement&&)       = delete;

            void bind(std::vector<std::string> const & params)
            {
                std::size_t i = 0;
                for (auto const & value : params) {
                    int const rc = sqlite3_bind_text(
                        stmt_, static_cast<int>(i) + 1, value.data(), static_cast<int>(value.size()), SQLITE_TRANSIENT);
                    if (rc != SQLITE_OK) {
                        fail(db_, "sqlite bind");
                    }
                    ++i;
                }
            }

            sqlite3_stmt* get() const noexcept
            {
                return stmt_;
            }

            std::vector<std::string> row() const
            {
                std::vector<std::string> values;
                int const count = sqlite3_column_count(stmt_);
                values.reserve(static_cast<std::size_t>(count));
                for (int i = 0; i < count; ++i) {
                    unsigned char const * text = sqlite3_column_text(stmt_, i);
                    if (text == nullptr) {
                        values.emplace_back();
                    } else {
                        int const bytes       = sqlite3_column_bytes(stmt_, i);
                        auto const byte_count = static_cast<std::size_t>(bytes > 0 ? bytes : 0);
                        std::string value(byte_count, '\0');
                        if (byte_count > 0) {
                            std::memcpy(value.data(), text, byte_count);
                        }
                        values.emplace_back(std::move(value));
                    }
                }
                return values;
            }

        private:
            sqlite3* db_        = nullptr;
            sqlite3_stmt* stmt_ = nullptr;
    };

} // namespace

SqliteDb::SqliteDb(std::filesystem::path const & path)
{
    bool const existed     = std::filesystem::exists(path);
    std::string const file = path.string();
    int const rc           = sqlite3_open_v2(file.c_str(), &db_, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE, nullptr);
    // On failure sqlite3 still returns a handle that must be closed; keep it so
    // later operations surface SQLite's own error message.
    open_ = (rc == SQLITE_OK);
    if (!open_) {
        return;
    }
    // Multiple connections share the database files (the monitor appends to
    // check_history.db while the web server reads it): wait for short write
    // locks instead of failing with SQLITE_BUSY.
    (void)sqlite3_busy_timeout(db_, 5000);
#ifndef _WIN32
    if (!existed && !restrict_permissions(path)) {
        sqlite3_close(db_);
        db_ = nullptr;
        throw std::runtime_error("cannot restrict permissions on " + file);
    }
#else
    (void)existed; // permission restriction is a no-op on Windows
#endif
}

SqliteDb::~SqliteDb()
{
    if (db_ != nullptr) {
        sqlite3_close(db_);
    }
}

bool SqliteDb::open() const noexcept
{
    return open_ && db_ != nullptr;
}

void SqliteDb::exec(std::string_view sql)
{
    std::scoped_lock const lock(mutex_);
    exec_locked(sql);
}

void SqliteDb::exec_locked(std::string_view sql)
{
    if (db_ == nullptr) {
        throw std::runtime_error("sqlite exec: database is not open");
    }
    std::string const text(sql);
    char* message            = nullptr;
    int const rc             = sqlite3_exec(db_, text.c_str(), nullptr, nullptr, &message);
    std::string const detail = message != nullptr ? message : "unknown error";
    sqlite3_free(message);
    if (rc != SQLITE_OK) {
        throw std::runtime_error("sqlite exec: " + detail);
    }
}

bool SqliteDb::execute(std::string_view sql, std::vector<std::string> const & params)
{
    std::scoped_lock const lock(mutex_);
    execute_locked(sql, params);
    return true;
}

void SqliteDb::execute_locked(std::string_view sql, std::vector<std::string> const & params)
{
    if (db_ == nullptr) {
        throw std::runtime_error("sqlite execute: database is not open");
    }
    Statement statement(db_, sql);
    statement.bind(params);
    int const rc = sqlite3_step(statement.get());
    if (rc != SQLITE_DONE && rc != SQLITE_ROW) {
        fail(db_, "sqlite step");
    }
}

std::vector<std::vector<std::string>> SqliteDb::query(std::string_view sql, std::vector<std::string> const & params)
{
    std::scoped_lock const lock(mutex_);
    return query_locked(sql, params);
}

std::vector<std::vector<std::string>> SqliteDb::query_locked(
    std::string_view sql, std::vector<std::string> const & params)
{
    if (db_ == nullptr) {
        throw std::runtime_error("sqlite query: database is not open");
    }
    Statement statement(db_, sql);
    statement.bind(params);
    std::vector<std::vector<std::string>> rows;
    while (true) {
        int const rc = sqlite3_step(statement.get());
        if (rc == SQLITE_DONE) {
            break;
        }
        if (rc != SQLITE_ROW) {
            fail(db_, "sqlite step");
        }
        rows.push_back(statement.row());
    }
    return rows;
}

SqliteDb::Transaction::Transaction(SqliteDb& db) : db_(db), lock_(db.mutex_)
{
    db_.exec_locked("BEGIN IMMEDIATE");
    active_ = true;
}

SqliteDb::Transaction::~Transaction()
{
    if (!active_) {
        return;
    }
    try {
        db_.exec_locked("ROLLBACK");
    } catch (...) {
        // A failed rollback must not throw from a destructor.
    }
}

void SqliteDb::Transaction::commit()
{
    db_.exec_locked("COMMIT");
    active_ = false;
}

bool SqliteDb::Transaction::execute(std::string_view sql, std::vector<std::string> const & params)
{
    db_.execute_locked(sql, params);
    return true;
}

std::vector<std::vector<std::string>> SqliteDb::Transaction::query(
    std::string_view sql, std::vector<std::string> const & params)
{
    return db_.query_locked(sql, params);
}
