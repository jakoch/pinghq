// Copyright 2025-2026 Jens A. Koch.
// SPDX-License-Identifier: MIT
// This file is part of jakoch/pinghq.

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <map>
#include <stdexcept>
#include <string>
#include <vector>

#include "core/auth/AuthManager.h"
#include "core/db/SqliteDb.h"
#include "test_util.h"

namespace
{

    void setup_schema(SqliteDb& db)
    {
        db.exec(
            "CREATE TABLE admin (id INTEGER PRIMARY KEY CHECK (id=1), "
            "password_hash TEXT NOT NULL, must_change_password INTEGER NOT NULL "
            "DEFAULT 1, created_at TEXT NOT NULL)");
        db.exec(
            "CREATE TABLE sessions (token TEXT PRIMARY KEY, csrf_token TEXT NOT "
            "NULL, created_at TEXT NOT NULL, expires_at TEXT NOT NULL)");
    }

    // White-box access to the private rate-limit table, used only to age samples
    // deterministically in the cleanup test (waiting 60 s in a unit test is not
    // practical). Explicit template instantiation grants this translation unit
    // access to the private member without changing the production header.
    using TimePoint  = std::chrono::steady_clock::time_point;
    using AttemptMap = std::map<std::string, std::vector<TimePoint>>;

    struct AttemptMapTag
    {
            using type = AttemptMap AuthManager::*;
            friend type access(AttemptMapTag);
    };

    template <typename Tag, typename Tag::type Member>
    struct PrivateGrant
    {
            friend typename Tag::type access(Tag)
            {
                return Member;
            }
    };

    template struct PrivateGrant<AttemptMapTag, &AuthManager::attempts_>;

    AttemptMap& attempts_of(AuthManager& auth)
    {
        return auth.*access(AttemptMapTag{});
    }

} // namespace

TEST_CASE("auth first-run provisioning and local login")
{
    auto dir = unique_temp_dir();
    SqliteDb db(dir / "pinghq.db");
    setup_schema(db);
    AuthManager auth(db);
    auth.provision_first_admin(dir);
    CHECK(std::filesystem::exists(AuthManager::first_password_file(dir)));
    auto const user = auth.authenticate("admin", read_text(AuthManager::first_password_file(dir)));
    REQUIRE(user.has_value());
    CHECK((user->role) == ("admin"));
    CHECK((user->username) == ("admin"));
    CHECK(user->must_change_password);
    CHECK_FALSE(auth.authenticate("admin", "wrong-password").has_value());
    CHECK_FALSE(auth.authenticate("nobody", "whatever-password").has_value());
    auth.provision_first_admin(dir); // provisioning is idempotent
    CHECK(auth.authenticate("admin", read_text(AuthManager::first_password_file(dir))).has_value());
}

TEST_CASE("auth migrates the legacy single admin and drops old sessions")
{
    auto dir = unique_temp_dir();
    SqliteDb db(dir / "pinghq.db");
    setup_schema(db);
    db.exec(
        "INSERT INTO admin (id, password_hash, must_change_password, created_at) "
        "VALUES (1, 'legacy-hash', 0, '2026-01-01T00:00:00Z')");
    db.exec(
        "INSERT INTO sessions (token, csrf_token, created_at, expires_at) "
        "VALUES ('old-token', 'csrf', '2026-01-01T00:00:00Z', '2999-01-01T00:00:00Z')");

    AuthManager auth(db);
    auto const users = auth.list_users();
    REQUIRE((users.size()) == (1));
    CHECK((users[0].id) == (1));
    CHECK((users[0].username) == ("admin"));
    CHECK((users[0].role) == ("admin"));
    CHECK_FALSE(users[0].must_change_password);
    // The ownerless session was dropped; the legacy table is gone.
    std::string csrf;
    CHECK_FALSE(auth.validate_session("old-token", csrf));
    CHECK(db.query("SELECT name FROM sqlite_master WHERE name = 'admin'", {}).empty());
}

TEST_CASE("auth session lifecycle carries the user and role")
{
    auto dir = unique_temp_dir();
    SqliteDb db(dir / "pinghq.db");
    setup_schema(db);
    AuthManager auth(db);
    auth.provision_first_admin(dir);
    auto const token = auth.issue_session(1);
    std::string csrf;
    int user_id = 0;
    std::string role;
    CHECK(auth.validate_session(token, csrf, &user_id, &role));
    CHECK((user_id) == (1));
    CHECK((role) == ("admin"));
    CHECK((csrf.size()) == (22)); // 16 bytes base64url
    auth.delete_session(token);
    CHECK_FALSE(auth.validate_session(token, csrf));

    auto const expired = auth.issue_session(1);
    CHECK(db.execute("UPDATE sessions SET expires_at = ? WHERE token = ?", {"2000-01-01T00:00:00Z", expired}));
    CHECK_FALSE(auth.validate_session(expired, csrf));
    CHECK(db.query("SELECT token FROM sessions WHERE token = ?", {expired}).empty());
}

TEST_CASE("auth password policy and rate limits")
{
    auto dir = unique_temp_dir();
    SqliteDb db(dir / "pinghq.db");
    setup_schema(db);
    AuthManager auth(db);
    auth.provision_first_admin(dir);
    auto pw = read_text(AuthManager::first_password_file(dir));
    CHECK_FALSE(auth.change_password(1, "wrong", "a-very-long-new-password"));
    CHECK_FALSE(auth.change_password(1, pw, "short"));
    CHECK_FALSE(auth.change_password(1, pw, "my-pinghq-admin-password"));
    // The common-password screen must run after the length gate, otherwise
    // every short denylist entry would be rejected for length alone.
    CHECK_FALSE(auth.change_password(1, pw, "password1234567"));
    auto const session = auth.issue_session(1);
    CHECK(auth.change_password(1, pw, "a-very-long-new-password"));
    CHECK_FALSE(auth.must_change_password(1));
    CHECK_FALSE(std::filesystem::exists(AuthManager::first_password_file(dir)));
    std::string csrf;
    CHECK_FALSE(auth.validate_session(session, csrf));
    CHECK(auth.authenticate("admin", "a-very-long-new-password").has_value());
    CHECK_FALSE(auth.authenticate("admin", pw).has_value());
    for (int i = 0; i < 5; ++i)
        auth.record_attempt("login", "127.0.0.1");
    CHECK(auth.rate_limited("login", "127.0.0.1"));
    CHECK_FALSE(auth.rate_limited("login", "127.0.0.2"));
    for (int i = 0; i < 29; ++i)
        auth.record_attempt("create", "127.0.0.1");
    CHECK_FALSE(auth.rate_limited("create", "127.0.0.1"));
    auth.record_attempt("create", "127.0.0.1");
    CHECK(auth.rate_limited("create", "127.0.0.1"));
    CHECK_FALSE(auth.rate_limited("create", "127.0.0.2"));
    // The v1 API bucket allows 600 requests per minute per address.
    for (int i = 0; i < 599; ++i)
        auth.record_attempt("api", "127.0.0.1");
    CHECK_FALSE(auth.rate_limited("api", "127.0.0.1"));
    auth.record_attempt("api", "127.0.0.1");
    CHECK(auth.rate_limited("api", "127.0.0.1"));
    CHECK_FALSE(auth.rate_limited("api", "127.0.0.2"));
}

TEST_CASE("auth tracks recent re-verification per session")
{
    auto dir = unique_temp_dir();
    SqliteDb db(dir / "pinghq.db");
    setup_schema(db);
    AuthManager auth(db);
    auth.provision_first_admin(dir);
    auto const user = auth.authenticate("admin", read_text(AuthManager::first_password_file(dir)));
    REQUIRE(user.has_value());
    auto const token = auth.issue_session(user->id);

    CHECK_FALSE(auth.recently_reverified(token));
    auth.mark_reverified(token);
    CHECK(auth.recently_reverified(token));
    CHECK_FALSE(auth.recently_reverified(token, std::chrono::seconds{0}));

    auto const other = auth.issue_session(user->id);
    CHECK_FALSE(auth.recently_reverified(other));

    auth.clear_reverified(token);
    CHECK_FALSE(auth.recently_reverified(token));

    auth.mark_reverified(token);
    auth.delete_session(token);
    CHECK_FALSE(auth.recently_reverified(token));

    // Credential and role changes drop every verification of the user.
    auto const password   = read_text(AuthManager::first_password_file(dir));
    auto const live_token = auth.issue_session(user->id);
    auth.mark_reverified(live_token);
    REQUIRE(auth.change_password(user->id, password, "a-very-long-new-password"));
    CHECK_FALSE(auth.recently_reverified(live_token));

    REQUIRE(auth.add_user("bob", "a-very-long-new-password", "viewer"));
    int bob_id = 0;
    for (auto const & managed : auth.list_users()) {
        if (managed.username == "bob") {
            bob_id = managed.id;
        }
    }
    REQUIRE((bob_id) > (0));

    auto const role_token = auth.issue_session(bob_id);
    auth.mark_reverified(role_token);
    REQUIRE(auth.set_user_role(bob_id, "operator"));
    CHECK_FALSE(auth.recently_reverified(role_token));

    auto const reset_token = auth.issue_session(bob_id);
    auth.mark_reverified(reset_token);
    REQUIRE(auth.reset_user_password(bob_id).has_value());
    CHECK_FALSE(auth.recently_reverified(reset_token));

    auto const delete_token = auth.issue_session(bob_id);
    auth.mark_reverified(delete_token);
    REQUIRE(auth.delete_user(bob_id));
    CHECK_FALSE(auth.recently_reverified(delete_token));
}

TEST_CASE("auth manages users and roles")
{
    auto dir = unique_temp_dir();
    SqliteDb db(dir / "pinghq.db");
    setup_schema(db);
    AuthManager auth(db);
    auth.provision_first_admin(dir);

    REQUIRE(auth.add_user("alice", "alice-long-password", "viewer"));
    REQUIRE(auth.add_user("bob", "bob-long-password-x", "operator"));
    CHECK_FALSE(auth.add_user("alice", "another-long-password", "admin")); // duplicate
    CHECK_FALSE(auth.add_user("bad name", "another-long-password", "admin"));
    CHECK_FALSE(auth.add_user("carol", "another-long-password", "owner")); // unknown role
    CHECK_FALSE(auth.add_user("carol", "short", "admin"));                 // weak password

    auto const users = auth.list_users();
    REQUIRE((users.size()) == (3));
    CHECK((users[1].username) == ("alice"));
    CHECK((users[1].role) == ("viewer"));
    CHECK(users[1].must_change_password); // new local users must set their own password

    auto const alice = auth.authenticate("alice", "alice-long-password");
    REQUIRE(alice.has_value());
    auto const token = auth.issue_session(alice->id);
    std::string csrf;
    std::string role;
    REQUIRE(auth.validate_session(token, csrf, nullptr, &role));
    CHECK((role) == ("viewer"));

    CHECK(auth.set_user_role(alice->id, "admin"));
    CHECK((auth.user(alice->id)->role) == ("admin"));
    CHECK_FALSE(auth.set_user_role(alice->id, "owner"));
}

TEST_CASE("auth never removes the last admin or the break-glass account")
{
    auto dir = unique_temp_dir();
    SqliteDb db(dir / "pinghq.db");
    setup_schema(db);
    AuthManager auth(db);
    auth.provision_first_admin(dir);

    CHECK_FALSE(auth.delete_user(1));
    CHECK_FALSE(auth.set_user_role(1, "viewer"));
    REQUIRE(auth.add_user("second", "second-long-password", "admin"));
    auto const second = auth.list_users()[1];

    // The account holding local|admin is the break-glass path and survives
    // even when another admin exists.
    CHECK_FALSE(auth.delete_user(1));

    CHECK(auth.set_user_role(1, "operator"));
    CHECK_FALSE(auth.delete_user(second.id)); // second is now the only admin
    CHECK(auth.set_user_role(1, "admin"));
    CHECK(auth.delete_user(second.id));
}

TEST_CASE("auth does not reveal whether a username exists by skipping the hash")
{
    auto dir = unique_temp_dir();
    SqliteDb db(dir / "pinghq.db");
    setup_schema(db);
    AuthManager auth(db);
    auth.provision_first_admin(dir);

    // Both paths must run one Argon2 verification; only the outcome differs.
    auto const measure = [&auth](std::string_view username) {
        auto const started = std::chrono::steady_clock::now();
        CHECK_FALSE(auth.authenticate(username, "definitely-wrong-password").has_value());
        return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - started)
            .count();
    };
    auto const known   = measure("admin");
    auto const unknown = measure("no-such-user");
    // Same order of magnitude (the Argon2 work dominates both); a short-circuit
    // would make `unknown` virtually zero.
    CHECK((unknown) >= (known / 4));
}

TEST_CASE("auth user deletion cascades sessions and identities")
{
    auto dir = unique_temp_dir();
    SqliteDb db(dir / "pinghq.db");
    setup_schema(db);
    AuthManager auth(db);
    auth.provision_first_admin(dir);
    REQUIRE(auth.add_user("alice", "alice-long-password", "viewer"));
    auto const alice = auth.list_users()[1];
    REQUIRE(auth.add_identity(alice.id, "oidc|https://accounts.google.com|42", "oidc"));
    auto const token = auth.issue_session(alice.id);

    REQUIRE(auth.delete_user(alice.id));
    std::string csrf;
    CHECK_FALSE(auth.validate_session(token, csrf));
    CHECK_FALSE(auth.is_identity_allowed("oidc|https://accounts.google.com|42"));
    CHECK_FALSE(auth.user(alice.id).has_value());
}

TEST_CASE("auth reset password and unknown ids fail safely")
{
    auto dir = unique_temp_dir();
    SqliteDb db(dir / "pinghq.db");
    setup_schema(db);
    AuthManager auth(db);
    auth.provision_first_admin(dir);

    auto const token     = auth.issue_session(1);
    auto const temporary = auth.reset_user_password(1);
    REQUIRE(temporary.has_value());
    CHECK(auth.must_change_password(1));
    std::string csrf;
    CHECK_FALSE(auth.validate_session(token, csrf)); // reset invalidates sessions
    CHECK(auth.authenticate("admin", *temporary).has_value());

    CHECK_FALSE(auth.reset_user_password(999).has_value());
    CHECK_FALSE(auth.set_user_role(999, "admin"));
    CHECK_FALSE(auth.delete_user(999));
    CHECK_FALSE(auth.add_identity(999, "oidc|x|1", "oidc"));
    CHECK_FALSE(auth.change_password(999, "x", "a-very-long-new-password"));
    CHECK_FALSE(auth.user(999).has_value());
    CHECK(auth.must_change_password(999)); // fail closed for unknown users

    // A user without a password hash (OIDC-only) cannot log in locally.
    REQUIRE(auth.add_user("sso", "sso-long-password", "viewer"));
    auto const sso = auth.list_users()[1];
    REQUIRE(db.execute("UPDATE users SET password_hash = '' WHERE id = ?", {std::to_string(sso.id)}));
    CHECK_FALSE(auth.authenticate("sso", "sso-long-password").has_value());
}

TEST_CASE("auth rate-limit state is bounded")
{
    auto dir = unique_temp_dir();
    SqliteDb db(dir / "pinghq.db");
    setup_schema(db);
    AuthManager auth(db);
    auth.provision_first_admin(dir);
    for (int i = 0; i < 200; ++i) {
        auth.record_attempt("login", "10.0.0." + std::to_string(i));
    }
    REQUIRE(attempts_of(auth).size() == 200);

    // Age every sample past the 60 s window; the next call must sweep keys
    // other than the one being queried.
    auto const stale = std::chrono::steady_clock::now() - std::chrono::seconds(61);
    for (auto& entry : attempts_of(auth)) {
        std::fill(entry.second.begin(), entry.second.end(), stale);
    }
    CHECK_FALSE(auth.rate_limited("login", "10.0.0.0"));
    CHECK(attempts_of(auth).empty());
}

TEST_CASE("auth password change fails closed")
{
    auto dir = unique_temp_dir();
    SqliteDb db(dir / "pinghq.db");
    setup_schema(db);
    AuthManager auth(db);
    auth.provision_first_admin(dir);
    auto const pw      = read_text(AuthManager::first_password_file(dir));
    auto const session = auth.issue_session(1);
    db.exec(
        "CREATE TRIGGER deny_session_delete BEFORE DELETE ON sessions "
        "BEGIN SELECT RAISE(ABORT, 'blocked'); END");
    CHECK_THROWS_AS(auth.change_password(1, pw, "a-very-long-new-password"), std::runtime_error);
    CHECK(auth.authenticate("admin", pw).has_value());
    CHECK_FALSE(auth.authenticate("admin", "a-very-long-new-password").has_value());
    CHECK(auth.must_change_password(1));
    CHECK(std::filesystem::exists(AuthManager::first_password_file(dir)));
    std::string csrf;
    CHECK(auth.validate_session(session, csrf));

    db.exec("DROP TRIGGER deny_session_delete");
    CHECK(auth.change_password(1, pw, "a-very-long-new-password"));
    CHECK_FALSE(auth.validate_session(session, csrf));
}

TEST_CASE("auth lists and revokes sessions without exposing tokens")
{
    auto dir = unique_temp_dir();
    SqliteDb db(dir / "pinghq.db");
    setup_schema(db);
    AuthManager auth(db);
    auth.provision_first_admin(dir);
    auto const user = auth.authenticate("admin", read_text(AuthManager::first_password_file(dir)));
    REQUIRE(user.has_value());
    auto const first  = auth.issue_session(user->id);
    auto const second = auth.issue_session(user->id);

    auto const sessions = auth.list_sessions(user->id, first);
    REQUIRE((sessions.size()) == (2));
    int current_count = 0;
    for (auto const & session : sessions) {
        if (session.current) {
            ++current_count;
        }
        CHECK((session.created_at.size()) > (0));
        CHECK((session.expires_at.size()) > (0));
    }
    CHECK((current_count) == (1));

    std::int64_t other_id = 0;
    for (auto const & session : sessions) {
        if (!session.current) {
            other_id = session.id;
        }
    }
    REQUIRE((other_id) > (0));
    CHECK(auth.revoke_session(user->id, other_id));
    CHECK_FALSE(auth.revoke_session(user->id, other_id));
    CHECK((auth.list_sessions(user->id, first).size()) == (1));

    auto const third = auth.issue_session(user->id);
    CHECK((auth.revoke_other_sessions(user->id, first)) == (1));
    std::string csrf;
    CHECK_FALSE(auth.validate_session(third, csrf));
    CHECK(auth.validate_session(first, csrf));
}
