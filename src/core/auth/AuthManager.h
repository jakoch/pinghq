// Copyright 2025-2026 Jens A. Koch.
// SPDX-License-Identifier: MIT
// This file is part of jakoch/pinghq.

#pragma once

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

class SqliteDb;

// One admin-area user. The role lives here, so every identity of a user
// (local password, OIDC, GitHub) shares it.
struct UserInfo
{
        int id = 0;
        std::string username;
        std::string role; // 'viewer' | 'operator' | 'admin'
        bool must_change_password = false;
        bool has_password         = false;
        std::string created_at;
};

struct AdminIdentity
{
        int id      = 0;
        int user_id = 0;
        std::string identity_key;
        std::string type;
        std::string created_at;
};

// Owns the users, their identities, sessions, and the in-memory rate-limit
// buckets. All SQL values are bound; tokens and salts come from the OS CSPRNG.
class AuthManager
{
    public:
        explicit AuthManager(SqliteDb& db);

        AuthManager(AuthManager const &)            = delete;
        AuthManager& operator=(AuthManager const &) = delete;

        static std::string first_password_file(std::filesystem::path const & data_dir);

        // Idempotent: creates the bootstrap admin user only when the users table
        // is empty, and writes the one-time plaintext password to the data dir.
        void provision_first_admin(std::filesystem::path const & data_dir);

        // Local login. Returns nullopt for unknown username or wrong password.
        std::optional<UserInfo> authenticate(std::string_view username, std::string_view password);

        // Sessions carry the user id, so every request knows who and which role.
        std::string issue_session(int user_id);
        bool validate_session(
            std::string_view token, std::string& csrf_out, int* user_id_out = nullptr, std::string* role_out = nullptr);
        void delete_session(std::string_view token);

        // Step-up verification: a session that re-entered its password recently
        // may perform sensitive operations. In-memory only (a restart forgets
        // it), 300 s TTL, and cleared when the session or credentials change.
        void mark_reverified(std::string_view token);
        bool recently_reverified(std::string_view token, std::chrono::seconds ttl = std::chrono::seconds{300}) const;
        void clear_reverified(std::string_view token);

        // One active session of a user. `id` is the SQLite rowid, an opaque
        // handle for revocation: the session token itself is never exposed.
        struct SessionInfo
        {
                std::int64_t id = 0;
                std::string created_at;
                std::string expires_at;
                bool current = false;
        };
        std::vector<SessionInfo> list_sessions(int user_id, std::string_view current_token) const;
        bool revoke_session(int user_id, std::int64_t session_id);
        // Revokes every session of the user except `keep_token`; returns how many.
        int revoke_other_sessions(int user_id, std::string_view keep_token);

        std::optional<UserInfo> user(int user_id) const;
        bool must_change_password(int user_id) const;
        bool change_password(int user_id, std::string_view current, std::string_view next);

        // User management (callers must already be admins).
        std::vector<UserInfo> list_users() const;
        bool add_user(std::string_view username, std::string_view password, std::string_view role);
        bool set_user_role(int user_id, std::string_view role);
        bool delete_user(int user_id);
        // Returns a fresh plaintext password, or nullopt on failure.
        std::optional<std::string> reset_user_password(int user_id);

        // Identity allowlist. External identities are never auto-provisioned.
        bool is_identity_allowed(std::string_view identity_key);
        std::optional<UserInfo> user_for_identity(std::string_view identity_key);
        bool add_identity(int user_id, std::string_view identity_key, std::string_view type);
        bool remove_identity(int id);
        std::vector<AdminIdentity> list_identities();

        // `rate_limited` only inspects a bucket; `record_attempt` adds an attempt.
        // Buckets are "login" (5/60s) and "create" (30/60s), keyed by client IP.
        bool rate_limited(std::string_view bucket, std::string_view client_ip);
        void record_attempt(std::string_view bucket, std::string_view client_ip);

    private:
        void ensure_schema();
        void clear_reverified_for_user(int user_id);

        SqliteDb& db_;
        std::filesystem::path data_dir_;
        std::mutex rate_mutex_;
        std::map<std::string, std::vector<std::chrono::steady_clock::time_point>> attempts_;
        mutable std::mutex reverified_mutex_;
        std::map<std::string, std::chrono::steady_clock::time_point> reverified_;
};
