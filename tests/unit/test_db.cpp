// Copyright 2026 Jens A. Koch.
// SPDX-License-Identifier: MIT
// This file is part of jakoch/pinghq.

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <atomic>
#include <chrono>
#include <filesystem>
#include <stdexcept>
#include <thread>

#include "core/db/SqliteDb.h"
#include "test_util.h"

TEST_CASE("sqlite wrapper creates and persists data")
{
    auto dir = unique_temp_dir();
    {
        SqliteDb db(dir / "pinghq.db");
        REQUIRE(db.open());
        db.exec("CREATE TABLE t (id INTEGER PRIMARY KEY, v TEXT NOT NULL)");
        CHECK(db.execute("INSERT INTO t (v) VALUES (?)", {"a\"b"}));
        auto rows = db.query("SELECT v FROM t WHERE id = ?", {"1"});
        REQUIRE(rows.size() == 1);
        CHECK((rows[0][0]) == ("a\"b"));
    }
    SqliteDb again(dir / "pinghq.db");
    CHECK((again.query("SELECT v FROM t", {})[0][0]) == ("a\"b"));
}

TEST_CASE("sqlite wrapper reports errors")
{
    auto dir = unique_temp_dir();
    // A missing parent directory makes the connection unusable; the wrapper
    // reports that through open() and surfaces SQLite's error on first use.
    SqliteDb db(dir / "missing" / "pinghq.db");
    CHECK_FALSE(db.open());
    CHECK_THROWS_AS(db.exec("CREATE TABLE"), std::runtime_error);
    CHECK_THROWS_AS(db.execute("INSERT INTO t VALUES (?)", {"x"}), std::runtime_error);
    CHECK_THROWS_AS(db.query("SELECT 1", {}), std::runtime_error);
}

TEST_CASE("sqlite wrapper translates statement errors")
{
    auto dir = unique_temp_dir();
    SqliteDb db(dir / "pinghq.db");
    REQUIRE(db.open());
    db.exec("CREATE TABLE t (v TEXT NOT NULL CHECK (v <> 'bad'))");

    // Prepare-time errors from both entry points.
    CHECK_THROWS_AS(db.execute("INSERT INTO missing_t VALUES (?)", {"x"}), std::runtime_error);
    CHECK_THROWS_AS(db.query("SELECT * FROM missing_t", {}), std::runtime_error);
    // Bind-time error: more parameters than placeholders.
    CHECK_THROWS_AS(db.execute("INSERT INTO t (v) VALUES (?)", {"ok", "extra"}), std::runtime_error);
    // Step-time error: CHECK constraint violation.
    CHECK_THROWS_AS(db.execute("INSERT INTO t (v) VALUES (?)", {"bad"}), std::runtime_error);
}

TEST_CASE("sqlite connections wait for a short lock instead of failing")
{
    auto dir = unique_temp_dir();
    SqliteDb writer(dir / "shared.db");
    SqliteDb reader(dir / "shared.db");
    writer.exec("CREATE TABLE t (id INTEGER PRIMARY KEY, v TEXT)");
    writer.exec("INSERT INTO t (v) VALUES ('x')");

    std::atomic<bool> locked{false};
    std::thread holder([&] {
        writer.exec("BEGIN EXCLUSIVE");
        locked.store(true);
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
        writer.exec("COMMIT");
    });
    while (!locked.load()) {
        std::this_thread::yield();
    }
    // Without a busy timeout this step fails immediately with SQLITE_BUSY.
    CHECK_NOTHROW(reader.query("SELECT v FROM t", {}));
    holder.join();
}

#ifndef _WIN32
TEST_CASE("sqlite wrapper creates owner-only database file")
{
    auto dir        = unique_temp_dir();
    auto const path = dir / "pinghq.db";
    {
        SqliteDb db(path);
        REQUIRE(db.open());
    }
    auto const perms = std::filesystem::status(path).permissions();
    CHECK(
        (perms & (std::filesystem::perms::group_all | std::filesystem::perms::others_all)) ==
        std::filesystem::perms::none);
}
#endif

TEST_CASE("sqlite transaction commits or rolls back as a unit")
{
    auto dir = unique_temp_dir();
    SqliteDb db(dir / "pinghq.db");
    REQUIRE(db.open());
    db.exec("CREATE TABLE t (v TEXT NOT NULL)");

    {
        SqliteDb::Transaction tx(db);
        REQUIRE(tx.execute("INSERT INTO t (v) VALUES (?)", {"a"}));
        REQUIRE(tx.execute("INSERT INTO t (v) VALUES (?)", {"b"}));
        // Uncommitted rows are invisible to other connections.
        SqliteDb reader(dir / "pinghq.db");
        CHECK(reader.query("SELECT v FROM t", {}).empty());
        tx.commit();
    }
    CHECK((db.query("SELECT COUNT(*) FROM t", {})[0][0]) == ("2"));

    // Leaving the scope without commit rolls everything back.
    try {
        SqliteDb::Transaction tx(db);
        REQUIRE(tx.execute("INSERT INTO t (v) VALUES (?)", {"c"}));
        throw std::runtime_error("abort");
    } catch (std::runtime_error const &) {
    }
    CHECK((db.query("SELECT COUNT(*) FROM t", {})[0][0]) == ("2"));
}
