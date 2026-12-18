// Copyright 2025-2026 Jens A. Koch.
// SPDX-License-Identifier: MIT
// This file is part of jakoch/pinghq.

#include "AuthManager.h"

#include <filesystem>
#include <ios>
#include <mutex>
#include <string_view>
#include <sys/types.h>

#include <argon2.h>

#include "core/db/SqliteDb.h"
#include "core/os/VarargsShims.h"

#ifdef _WIN32
// clang-format off
    // windows.h must be included before bcrypt.h (it defines NTSTATUS etc.).
    #include <windows.h>

    #include <bcrypt.h>
// clang-format on
#else
    #include <fcntl.h>
    #include <unistd.h>
#endif

#include <algorithm>
#include <array>
#include <cctype>
#include <cerrno>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <ctime>
#include <fstream>
#include <iomanip>
#include <map>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

namespace
{

    constexpr std::uint32_t kTimeCost             = 2;
    constexpr std::uint32_t kMemoryCost           = 16 * 1024; // KiB
    constexpr std::uint32_t kParallelism          = 1;
    constexpr std::size_t kHashLength             = 32;
    constexpr std::size_t kSaltLength             = 16;
    constexpr std::size_t kBootstrapPasswordBytes = 24;
    constexpr std::size_t kSessionTokenBytes      = 32;
    constexpr std::size_t kCsrfTokenBytes         = 16;
    constexpr auto kSessionLifetime               = std::chrono::minutes(30);
    constexpr auto kRateWindow                    = std::chrono::seconds(60);

    std::vector<unsigned char> random_bytes(std::size_t count)
    {
        std::vector<unsigned char> bytes(count);
#ifdef _WIN32
        if (!BCRYPT_SUCCESS(BCryptGenRandom(
                nullptr, bytes.data(), static_cast<ULONG>(bytes.size()), BCRYPT_USE_SYSTEM_PREFERRED_RNG))) {
            throw std::runtime_error("BCryptGenRandom failed");
        }
#else
        std::ifstream urandom("/dev/urandom", std::ios::binary);
        if (!urandom) {
            throw std::runtime_error("cannot open /dev/urandom");
        }
        std::string tmp(bytes.size(), '\0');
        urandom.read(tmp.data(), static_cast<std::streamsize>(tmp.size()));
        if (!urandom) {
            throw std::runtime_error("cannot read /dev/urandom");
        }
        if (!tmp.empty()) {
            std::memcpy(bytes.data(), tmp.data(), tmp.size());
        }
#endif
        return bytes;
    }

    std::string base64url(std::vector<unsigned char> const & bytes)
    {
        constexpr std::string_view alphabet = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
        std::string encoded;
        encoded.reserve(((bytes.size() * 4) + 2) / 3);
        std::size_t i = 0;
        for (; i + 3 <= bytes.size(); i += 3) {
            std::uint32_t const value = (static_cast<std::uint32_t>(bytes.at(i)) << 16) |
                                        (static_cast<std::uint32_t>(bytes.at(i + 1)) << 8) |
                                        static_cast<std::uint32_t>(bytes.at(i + 2));
            encoded.push_back(alphabet.at((value >> 18) & 0x3FU));
            encoded.push_back(alphabet.at((value >> 12) & 0x3FU));
            encoded.push_back(alphabet.at((value >> 6) & 0x3FU));
            encoded.push_back(alphabet.at(value & 0x3FU));
        }
        if (i < bytes.size()) {
            std::uint32_t value = static_cast<std::uint32_t>(bytes.at(i)) << 16;
            if (i + 1 < bytes.size()) {
                value |= static_cast<std::uint32_t>(bytes.at(i + 1)) << 8;
            }
            encoded.push_back(alphabet.at((value >> 18) & 0x3FU));
            encoded.push_back(alphabet.at((value >> 12) & 0x3FU));
            if (i + 1 < bytes.size()) {
                encoded.push_back(alphabet.at((value >> 6) & 0x3FU));
            }
        }
        return encoded;
    }

    std::string timestamp(std::chrono::system_clock::time_point when)
    {
        std::time_t const seconds = std::chrono::system_clock::to_time_t(when);
        std::tm utc{};
#ifdef _WIN32
        if (gmtime_s(&utc, &seconds) != 0) {
            throw std::runtime_error("gmtime_s failed");
        }
#else
        if (gmtime_r(&seconds, &utc) == nullptr) {
            throw std::runtime_error("gmtime_r failed");
        }
#endif
        std::ostringstream out;
        out << std::put_time(&utc, "%Y-%m-%dT%H:%M:%SZ");
        return out.str();
    }

    std::string now_timestamp()
    {
        return timestamp(std::chrono::system_clock::now());
    }

    bool password_allowed(std::string_view password)
    {
        if (password.size() < 15) {
            return false;
        }
        std::string lowered;
        lowered.reserve(password.size());
        for (char const raw : password) {
            auto const c = static_cast<unsigned char>(raw);
            lowered.push_back(static_cast<char>(std::tolower(c)));
        }
        if (lowered.find("pinghq") != std::string::npos || lowered.find("admin") != std::string::npos) {
            return false;
        }
        // ASVS #78 screens against common passwords that pass *this* policy. The
        // length gate above already eliminates the classic short entries, so keep
        // them for completeness and also deny their common 15+-character forms.
        constexpr std::array<std::string_view, 30> common_passwords = {
            "password",
            "12345678",
            "qwerty",
            "letmein",
            "password1234567",
            "password12345678",
            "password123456789",
            "password1234567890",
            "passwordpassword",
            "passw0rd1234567",
            "123456789012345",
            "1234567890123456",
            "12345678901234567890",
            "123123123123123",
            "111111111111111",
            "000000000000000",
            "qwerty123456789",
            "qwertyuiop12345",
            "qwertyuiop123456",
            "1q2w3e4r5t6y7u8i",
            "zaq12wsx1234567",
            "abc123456789012",
            "abcdef123456789",
            "letmein12345678",
            "iloveyou1234567",
            "iloveyou12345678",
            "welcome12345678",
            "welcome123456789",
            "sunshine1234567",
            "princess1234567"};
        return std::ranges::none_of(common_passwords, [&lowered](std::string_view const bad) {
            return lowered == bad;
        });
    }

    std::string hash_password(std::string_view password)
    {
        auto const salt = random_bytes(kSaltLength);
        std::array<char, 512> encoded{};
        void const * bytes = password.empty() ? "" : password.data();
        int const rc       = argon2id_hash_encoded(
            kTimeCost,
            kMemoryCost,
            kParallelism,
            bytes,
            password.size(),
            salt.data(),
            salt.size(),
            kHashLength,
            encoded.data(),
            encoded.size());
        if (rc != ARGON2_OK) {
            throw std::runtime_error(std::string("argon2id hash failed: ") + argon2_error_message(rc));
        }
        return {encoded.data()};
    }

    // Write the bootstrap password with owner-only permissions from the start, so
    // it is never briefly readable by other users.
    void write_private_file(std::filesystem::path const & path, std::string const & contents)
    {
#ifndef _WIN32
        int const fd = pinghq_open(path.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
        if (fd < 0) {
            throw std::runtime_error("cannot create " + path.string() + ": " + std::strerror(errno));
        }
        std::size_t written = 0;
        while (written < contents.size()) {
            std::string_view remaining = std::string_view(contents);
            remaining.remove_prefix(written);
            ssize_t const count = ::write(fd, remaining.data(), remaining.size());
            if (count <= 0) {
                int const error = errno;
                ::close(fd);
                throw std::runtime_error("cannot write " + path.string() + ": " + std::strerror(error));
            }
            written += static_cast<std::size_t>(count);
        }
        if (::close(fd) != 0) {
            throw std::runtime_error("cannot close " + path.string() + ": " + std::strerror(errno));
        }
#else
        std::ofstream out(path, std::ios::binary | std::ios::trunc);
        if (!out) {
            throw std::runtime_error("cannot create " + path.string());
        }
        out.write(contents.data(), static_cast<std::streamsize>(contents.size()));
        out.close();
        if (!out) {
            throw std::runtime_error("cannot write " + path.string());
        }
#endif
    }

    int limit_for(std::string_view bucket)
    {
        if (bucket == "login") {
            return 5;
        }
        if (bucket == "create") {
            return 30;
        }
        if (bucket == "api") {
            return 600;
        }
        if (bucket == "reverify") {
            return 5;
        }
        return 0;
    }

    std::string attempt_key(std::string_view bucket, std::string_view client_ip)
    {
        return std::string(bucket) + "\x1F" + std::string(client_ip);
    }

    using AttemptMap = std::map<std::string, std::vector<std::chrono::steady_clock::time_point>>;

    void prune_old_attempts(
        std::vector<std::chrono::steady_clock::time_point>& attempts, std::chrono::steady_clock::time_point cutoff)
    {
        auto removed = std::ranges::remove_if(attempts, [cutoff](auto const & at) {
            return at <= cutoff;
        });
        attempts.erase(removed.begin(), removed.end());
    }

    // Sweep every key on each call, not just the key being queried. A key with no
    // sample inside the window is erased immediately, so the table stays bounded
    // by the number of requests seen in the last 60 seconds instead of growing
    // forever with IPs that never return.
    void sweep_stale_keys(AttemptMap& attempts, std::chrono::steady_clock::time_point cutoff)
    {
        for (auto it = attempts.begin(); it != attempts.end();) {
            prune_old_attempts(it->second, cutoff);
            if (it->second.empty()) {
                it = attempts.erase(it);
            } else {
                ++it;
            }
        }
    }

    // Helper to get dummy hash for timing-safe verification without exit-time destructor.
    std::string const & dummy_hash()
    {
        static auto const * hash = new std::string(hash_password("pinghq-dummy-timing-password"));
        return *hash;
    }

} // namespace

AuthManager::AuthManager(SqliteDb& db) : db_(db)
{
    ensure_schema();
}

namespace
{

    constexpr std::array<std::string_view, 3> kRoles = {"viewer", "operator", "admin"};

    bool valid_role(std::string_view role)
    {
        return std::ranges::find(kRoles, role) != std::end(kRoles);
    }

    bool valid_username(std::string_view username)
    {
        if (username.empty() || username.size() > 64) {
            return false;
        }
        return std::ranges::all_of(username, [](char ch) {
            return (ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') || ch == '.' ||
                   ch == '_' || ch == '-';
        });
    }

    bool table_exists(SqliteDb& db, std::string_view table)
    {
        return !db.query("SELECT name FROM sqlite_master WHERE type='table' AND name = ?", {std::string(table)})
                    .empty();
    }

    bool has_column(SqliteDb& db, std::string_view table, std::string_view column)
    {
        auto const rows = db.query("PRAGMA table_info(" + std::string(table) + ")", {});
        return std::ranges::any_of(rows, [column](std::vector<std::string> const & row) {
            return row.size() > 1 && row.at(1) == column;
        });
    }

    // True when some *other* admin can still log in with a password, i.e.
    // removing this user's password login would not remove every break-glass path.
    bool other_password_admin(SqliteDb& db, int user_id)
    {
        return !db.query(
                      "SELECT id FROM users WHERE role = 'admin' AND password_hash IS NOT NULL "
                      "AND password_hash != '' AND id != ?",
                      {std::to_string(user_id)})
                    .empty();
    }

    // Columns: id, username, password_hash, role, must_change_password, created_at.
    UserInfo read_user(std::vector<std::string> const & row)
    {
        UserInfo user;
        if (row.size() < 6) {
            return user;
        }
        user.id                   = std::stoi(row.at(0));
        user.username             = row.at(1);
        user.has_password         = !row.at(2).empty();
        user.role                 = row.at(3);
        user.must_change_password = row.at(4) != "0";
        user.created_at           = row.at(5);
        return user;
    }

    constexpr char const * kUserColumns = "id, username, password_hash, role, must_change_password, created_at";

} // namespace

void AuthManager::ensure_schema()
{
    db_.exec(
        "CREATE TABLE IF NOT EXISTS users ("
        "id INTEGER PRIMARY KEY AUTOINCREMENT,"
        "username TEXT NOT NULL UNIQUE,"
        "password_hash TEXT,"
        "role TEXT NOT NULL,"
        "must_change_password INTEGER NOT NULL DEFAULT 0,"
        "created_at TEXT NOT NULL)");

    // The legacy single-admin row becomes user 1 (an admin), then the old
    // table is dropped so there is exactly one source of truth.
    if (db_.query("SELECT id FROM users LIMIT 1", {}).empty() && table_exists(db_, "admin")) {
        auto const rows =
            db_.query("SELECT password_hash, must_change_password, created_at FROM admin WHERE id = 1", {});
        db_.exec("BEGIN IMMEDIATE");
        try {
            if (!rows.empty() && rows.at(0).size() >= 3) {
                db_.execute(
                    "INSERT INTO users (id, username, password_hash, role, must_change_password, created_at) "
                    "VALUES (1, 'admin', ?, 'admin', ?, ?)",
                    {rows.at(0).at(0), rows.at(0).at(1) == "0" ? "0" : "1", rows.at(0).at(2)});
            }
            db_.exec("DROP TABLE admin");
            db_.exec("COMMIT");
        } catch (...) {
            try {
                db_.exec("ROLLBACK");
            } catch (...) {
            }
            throw;
        }
    }

    db_.exec(
        "CREATE TABLE IF NOT EXISTS admin_identities ("
        "id INTEGER PRIMARY KEY AUTOINCREMENT,"
        "user_id INTEGER NOT NULL,"
        "identity_key TEXT NOT NULL UNIQUE,"
        "type TEXT NOT NULL,"
        "created_at TEXT NOT NULL)");
    if (!has_column(db_, "admin_identities", "user_id")) {
        // Pre-multi-user identities all belonged to the single admin.
        db_.exec("ALTER TABLE admin_identities ADD COLUMN user_id INTEGER NOT NULL DEFAULT 1");
    }

    // Sessions now carry their user. Old rows have no owner, so drop them;
    // they expire after 30 minutes anyway and re-login is cheap.
    if (!has_column(db_, "sessions", "user_id")) {
        db_.exec("ALTER TABLE sessions ADD COLUMN user_id INTEGER");
        db_.exec("DELETE FROM sessions");
    }
}

std::string AuthManager::first_password_file(std::filesystem::path const & data_dir)
{
    return (data_dir / "initial_admin_password").string();
}

void AuthManager::provision_first_admin(std::filesystem::path const & data_dir)
{
    data_dir_ = data_dir;
    if (db_.query("SELECT id FROM users LIMIT 1", {}).empty()) {
        std::string password = base64url(random_bytes(kBootstrapPasswordBytes));
        while (!password_allowed(password)) {
            password = base64url(random_bytes(kBootstrapPasswordBytes));
        }
        std::error_code ec;
        std::filesystem::create_directories(data_dir, ec);
        write_private_file(first_password_file(data_dir), password);
        db_.execute(
            "INSERT INTO users (id, username, password_hash, role, must_change_password, created_at) "
            "VALUES (1, 'admin', ?, 'admin', 1, ?)",
            {hash_password(password), now_timestamp()});
    }
    // Marker row for the break-glass account; it is displayed but never removable.
    db_.execute(
        "INSERT OR IGNORE INTO admin_identities (user_id, identity_key, type, created_at) "
        "VALUES (1, 'local|admin', 'local', ?)",
        {now_timestamp()});
}

std::optional<UserInfo> AuthManager::authenticate(std::string_view username, std::string_view password)
{
    auto const rows =
        db_.query("SELECT " + std::string(kUserColumns) + " FROM users WHERE username = ?", {std::string(username)});
    bool const has_hash = !rows.empty() && rows.at(0).size() >= 6 && !rows.at(0).at(2).empty();
    // Always run exactly one Argon2 verification, even for unknown users or
    // OIDC-only accounts without a password, so response time does not reveal
    // which usernames exist.
    std::string const & hash = has_hash ? rows.at(0).at(2) : dummy_hash();
    void const * bytes       = password.empty() ? "" : password.data();
    int const verified       = argon2id_verify(hash.c_str(), bytes, password.size());
    if (!has_hash || verified != ARGON2_OK) {
        return std::nullopt;
    }
    return read_user(rows.at(0));
}

std::string AuthManager::issue_session(int user_id)
{
    std::string const token = base64url(random_bytes(kSessionTokenBytes));
    std::string const csrf  = base64url(random_bytes(kCsrfTokenBytes));
    auto const issued       = std::chrono::system_clock::now();
    db_.execute(
        "INSERT INTO sessions (token, user_id, csrf_token, created_at, expires_at) "
        "VALUES (?, ?, ?, ?, ?)",
        {token, std::to_string(user_id), csrf, timestamp(issued), timestamp(issued + kSessionLifetime)});
    return token;
}

bool AuthManager::validate_session(
    std::string_view token, std::string& csrf_out, int* user_id_out, std::string* role_out)
{
    if (token.empty()) {
        return false;
    }
    auto const rows = db_.query(
        "SELECT s.csrf_token, s.expires_at, s.user_id, u.role FROM sessions s "
        "LEFT JOIN users u ON u.id = s.user_id WHERE s.token = ?",
        {std::string(token)});
    if (rows.empty() || rows.at(0).size() < 4) {
        return false;
    }
    // Absolute expiry, checked on every request; never refreshed.
    if (rows.at(0).at(1) <= now_timestamp() || rows.at(0).at(2).empty() || rows.at(0).at(3).empty()) {
        delete_session(token);
        return false;
    }
    csrf_out = rows.at(0).at(0);
    if (user_id_out != nullptr) {
        *user_id_out = std::stoi(rows.at(0).at(2));
    }
    if (role_out != nullptr) {
        *role_out = rows.at(0).at(3);
    }
    return true;
}

void AuthManager::delete_session(std::string_view token)
{
    if (!token.empty()) {
        clear_reverified(token);
        db_.execute("DELETE FROM sessions WHERE token = ?", {std::string(token)});
    }
}

void AuthManager::mark_reverified(std::string_view token)
{
    std::scoped_lock const lock(reverified_mutex_);
    reverified_[std::string(token)] = std::chrono::steady_clock::now();
}

bool AuthManager::recently_reverified(std::string_view token, std::chrono::seconds ttl) const
{
    std::scoped_lock const lock(reverified_mutex_);
    auto const it = reverified_.find(std::string(token));
    if (it == reverified_.end()) {
        return false;
    }
    return std::chrono::steady_clock::now() - it->second < ttl;
}

void AuthManager::clear_reverified(std::string_view token)
{
    std::scoped_lock const lock(reverified_mutex_);
    reverified_.erase(std::string(token));
}

std::vector<AuthManager::SessionInfo> AuthManager::list_sessions(int user_id, std::string_view current_token) const
{
    std::vector<SessionInfo> sessions;
    auto const rows = db_.query(
        "SELECT rowid, token, created_at, expires_at FROM sessions WHERE user_id = ? AND expires_at > ? ORDER BY rowid",
        {std::to_string(user_id), now_timestamp()});
    for (auto const & row : rows) {
        if (row.size() < 4) {
            continue;
        }
        sessions.push_back(
            SessionInfo{
                .id         = std::stoll(row.at(0)),
                .created_at = row.at(2),
                .expires_at = row.at(3),
                .current    = row.at(1) == current_token});
    }
    return sessions;
}

bool AuthManager::revoke_session(int user_id, std::int64_t session_id)
{
    auto const rows = db_.query(
        "SELECT token FROM sessions WHERE rowid = ? AND user_id = ?",
        {std::to_string(session_id), std::to_string(user_id)});
    if (rows.empty() || rows.at(0).empty()) {
        return false;
    }
    clear_reverified(rows.at(0).at(0));
    return db_.execute(
        "DELETE FROM sessions WHERE rowid = ? AND user_id = ?", {std::to_string(session_id), std::to_string(user_id)});
}

int AuthManager::revoke_other_sessions(int user_id, std::string_view keep_token)
{
    int revoked = 0;
    for (auto const & row : db_.query(
             "SELECT token FROM sessions WHERE user_id = ? AND token != ?",
             {std::to_string(user_id), std::string(keep_token)})) {
        if (row.empty()) {
            continue;
        }
        clear_reverified(row.at(0));
        if (db_.execute("DELETE FROM sessions WHERE token = ?", {row.at(0)})) {
            ++revoked;
        }
    }
    return revoked;
}

// Every session of the user loses its step-up state, e.g. after a role or
// password change: verification must not outlive the credentials it proved.
void AuthManager::clear_reverified_for_user(int user_id)
{
    std::vector<std::string> tokens;
    for (auto const & row : db_.query("SELECT token FROM sessions WHERE user_id = ?", {std::to_string(user_id)})) {
        if (!row.empty()) {
            tokens.push_back(row.at(0));
        }
    }
    std::scoped_lock const lock(reverified_mutex_);
    for (auto const & token : tokens) {
        reverified_.erase(token);
    }
}

std::optional<UserInfo> AuthManager::user(int user_id) const
{
    auto const rows =
        db_.query("SELECT " + std::string(kUserColumns) + " FROM users WHERE id = ?", {std::to_string(user_id)});
    if (rows.empty()) {
        return std::nullopt;
    }
    auto user_info = read_user(rows.at(0));
    return user_info.id == 0 ? std::nullopt : std::optional<UserInfo>(std::move(user_info));
}

bool AuthManager::must_change_password(int user_id) const
{
    auto const info = user(user_id);
    return !info || info->must_change_password;
}

bool AuthManager::change_password(int user_id, std::string_view current, std::string_view next)
{
    auto const rows = db_.query("SELECT password_hash FROM users WHERE id = ?", {std::to_string(user_id)});
    if (rows.empty() || rows.at(0).empty() || rows.at(0).at(0).empty()) {
        return false;
    }
    void const * current_bytes = current.empty() ? "" : current.data();
    if (argon2id_verify(rows.at(0).at(0).c_str(), current_bytes, current.size()) != ARGON2_OK) {
        return false;
    }
    if (!password_allowed(next)) {
        return false;
    }
    std::string const hash = hash_password(next);
    db_.exec("BEGIN IMMEDIATE");
    try {
        db_.execute(
            "UPDATE users SET password_hash = ?, must_change_password = 0 WHERE id = ?",
            {hash, std::to_string(user_id)});
        clear_reverified_for_user(user_id);
        db_.execute("DELETE FROM sessions WHERE user_id = ?", {std::to_string(user_id)});
        db_.exec("COMMIT");
    } catch (...) {
        try {
            db_.exec("ROLLBACK");
        } catch (...) {
        }
        throw;
    }
    // The one-time bootstrap file belongs to the first admin only.
    if (!data_dir_.empty() && user_id == 1) {
        std::error_code ec;
        std::filesystem::remove(first_password_file(data_dir_), ec);
    }
    return true;
}

std::vector<UserInfo> AuthManager::list_users() const
{
    std::vector<UserInfo> users;
    for (auto const & row : db_.query("SELECT " + std::string(kUserColumns) + " FROM users ORDER BY id", {})) {
        auto user_info = read_user(row);
        if (user_info.id != 0) {
            users.push_back(std::move(user_info));
        }
    }
    return users;
}

bool AuthManager::add_user(std::string_view username, std::string_view password, std::string_view role)
{
    if (!valid_username(username) || !valid_role(role) || !password_allowed(password)) {
        return false;
    }
    if (!db_.query("SELECT id FROM users WHERE username = ?", {std::string(username)}).empty()) {
        return false;
    }
    return db_.execute(
        "INSERT INTO users (username, password_hash, role, must_change_password, created_at) "
        "VALUES (?, ?, ?, 1, ?)",
        {std::string(username), hash_password(password), std::string(role), now_timestamp()});
}

bool AuthManager::set_user_role(int user_id, std::string_view role)
{
    if (!valid_role(role)) {
        return false;
    }
    auto const info = user(user_id);
    if (!info) {
        return false;
    }
    // Never leave the system without an admin, nor without an admin who can
    // still log in with a password (break-glass).
    if (info->role == "admin" && role != "admin") {
        auto const admins = db_.query("SELECT id FROM users WHERE role = 'admin'", {});
        if (admins.size() <= 1 || (info->has_password && !other_password_admin(db_, user_id))) {
            return false;
        }
    }
    bool const updated =
        db_.execute("UPDATE users SET role = ? WHERE id = ?", {std::string(role), std::to_string(user_id)});
    if (updated) {
        clear_reverified_for_user(user_id);
    }
    return updated;
}

bool AuthManager::delete_user(int user_id)
{
    auto const info = user(user_id);
    if (!info) {
        return false;
    }
    // The account holding the local marker is the break-glass path.
    if (!db_.query("SELECT id FROM admin_identities WHERE user_id = ? AND type = 'local'", {std::to_string(user_id)})
             .empty()) {
        return false;
    }
    if (info->role == "admin") {
        auto const admins = db_.query("SELECT id FROM users WHERE role = 'admin'", {});
        if (admins.size() <= 1 || (info->has_password && !other_password_admin(db_, user_id))) {
            return false;
        }
    }
    db_.exec("BEGIN IMMEDIATE");
    try {
        clear_reverified_for_user(user_id);
        db_.execute("DELETE FROM sessions WHERE user_id = ?", {std::to_string(user_id)});
        db_.execute("DELETE FROM admin_identities WHERE user_id = ? AND type != 'local'", {std::to_string(user_id)});
        db_.execute("DELETE FROM users WHERE id = ?", {std::to_string(user_id)});
        db_.exec("COMMIT");
    } catch (...) {
        try {
            db_.exec("ROLLBACK");
        } catch (...) {
        }
        throw;
    }
    return true;
}

std::optional<std::string> AuthManager::reset_user_password(int user_id)
{
    if (!user(user_id)) {
        return std::nullopt;
    }
    std::string password = base64url(random_bytes(kBootstrapPasswordBytes));
    while (!password_allowed(password)) {
        password = base64url(random_bytes(kBootstrapPasswordBytes));
    }
    db_.execute(
        "UPDATE users SET password_hash = ?, must_change_password = 1 WHERE id = ?",
        {hash_password(password), std::to_string(user_id)});
    clear_reverified_for_user(user_id);
    db_.execute("DELETE FROM sessions WHERE user_id = ?", {std::to_string(user_id)});
    return password;
}

bool AuthManager::is_identity_allowed(std::string_view identity_key)
{
    if (identity_key.empty()) {
        return false;
    }
    return !db_.query("SELECT id FROM admin_identities WHERE identity_key = ?", {std::string(identity_key)}).empty();
}

std::optional<UserInfo> AuthManager::user_for_identity(std::string_view identity_key)
{
    auto const rows = db_.query(
        "SELECT u.id, u.username, u.password_hash, u.role, u.must_change_password, u.created_at "
        "FROM users u JOIN admin_identities a ON a.user_id = u.id WHERE a.identity_key = ?",
        {std::string(identity_key)});
    if (rows.empty()) {
        return std::nullopt;
    }
    auto user_info = read_user(rows.at(0));
    if (user_info.id == 0) {
        return std::nullopt;
    }
    return user_info;
}

bool AuthManager::add_identity(int user_id, std::string_view identity_key, std::string_view type)
{
    if (identity_key.empty() || (type != "oidc" && type != "github") || !user(user_id)) {
        return false;
    }
    return db_.execute(
        "INSERT INTO admin_identities (user_id, identity_key, type, created_at) VALUES (?, ?, ?, ?)",
        {std::to_string(user_id), std::string(identity_key), std::string(type), now_timestamp()});
}

bool AuthManager::remove_identity(int id)
{
    if (id <= 0) {
        return false;
    }
    // The local marker row belongs to the break-glass account.
    if (!db_.query("SELECT id FROM admin_identities WHERE id = ? AND type = 'local'", {std::to_string(id)}).empty()) {
        return false;
    }
    return db_.execute("DELETE FROM admin_identities WHERE id = ?", {std::to_string(id)});
}

std::vector<AdminIdentity> AuthManager::list_identities()
{
    auto const rows =
        db_.query("SELECT id, user_id, identity_key, type, created_at FROM admin_identities ORDER BY id", {});
    std::vector<AdminIdentity> result;
    result.reserve(rows.size());
    for (auto const & row : rows) {
        if (row.size() < 5) {
            continue;
        }
        result.push_back(
            AdminIdentity{
                .id           = std::stoi(row.at(0)),
                .user_id      = std::stoi(row.at(1)),
                .identity_key = row.at(2),
                .type         = row.at(3),
                .created_at   = row.at(4)});
    }
    return result;
}

bool AuthManager::rate_limited(std::string_view bucket, std::string_view client_ip)
{
    int const limit = limit_for(bucket);
    if (limit == 0) {
        return false;
    }
    std::scoped_lock const lock(rate_mutex_);
    sweep_stale_keys(attempts_, std::chrono::steady_clock::now() - kRateWindow);
    auto const it = attempts_.find(attempt_key(bucket, client_ip));
    if (it == attempts_.end()) {
        return false;
    }
    return it->second.size() >= static_cast<std::size_t>(limit);
}

void AuthManager::record_attempt(std::string_view bucket, std::string_view client_ip)
{
    int const limit = limit_for(bucket);
    if (limit == 0) {
        return;
    }
    std::scoped_lock const lock(rate_mutex_);
    sweep_stale_keys(attempts_, std::chrono::steady_clock::now() - kRateWindow);
    attempts_[attempt_key(bucket, client_ip)].push_back(std::chrono::steady_clock::now());
}
