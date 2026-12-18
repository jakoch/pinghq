// Copyright 2026 Jens A. Koch.
// SPDX-License-Identifier: MIT
// This file is part of jakoch/pinghq.

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <filesystem>
#include <memory>
#include <stdexcept>
#include <string>

#include "core/config/Config.h"
#include "core/storage/Storage.h"
#include "core/web/WebServer.h"
#include "http_client.h"
#include "test_util.h"

namespace
{

    struct UsersTestSetup
    {
            std::filesystem::path dir;
            Storage storage;
            Config cfg;
            WebServer server;

            UsersTestSetup() : dir(unique_temp_dir()), server(storage)
            {
                auto svc  = std::make_shared<Service>();
                svc->id   = "web";
                svc->name = "Web";
                cfg.services.push_back(svc);
                storage.set_services({svc});

                cfg.web.enabled = true;
                cfg.web.bind    = "127.0.0.1";
                cfg.web.port    = 0;
                cfg.data_dir    = dir.string();
                server.start(cfg);
            }

            std::uint16_t port() const
            {
                return server.port();
            }

            // Logs in and completes the forced first password change.
            std::string login_user(
                std::string const & username, std::string const & password, std::string const & next_password)
            {
                auto const form         = http_get(port(), "/login");
                auto const nonce        = extract_hidden(form.body, "csrf");
                auto const nonce_cookie = form.header("Set-Cookie");
                auto const login        = http_post(
                    port(),
                    "/login",
                    "username=" + urlencode(username) + "&password=" + urlencode(password) + "&csrf=" + nonce,
                    nonce_cookie);
                if (login.status != 303) {
                    throw std::runtime_error("login_user: login failed for " + username);
                }
                std::string session = cookie_from_set_cookie(login.header("Set-Cookie"));
                if (login.header("Location") != "/admin/password") {
                    return session;
                }
                auto const page    = http_get(port(), "/admin/password", session);
                auto const csrf    = extract_hidden(page.body, "csrf");
                auto const changed = http_post(
                    port(),
                    "/admin/password",
                    "current_password=" + urlencode(password) + "&new_password=" + urlencode(next_password) +
                        "&csrf=" + urlencode(csrf),
                    session);
                if (changed.status != 303) {
                    throw std::runtime_error("login_user: password change failed for " + username);
                }
                // Changing a password invalidates its sessions; log in again.
                auto const form2  = http_get(port(), "/login");
                auto const login2 = http_post(
                    port(),
                    "/login",
                    "username=" + urlencode(username) + "&password=" + urlencode(next_password) +
                        "&csrf=" + extract_hidden(form2.body, "csrf"),
                    form2.header("Set-Cookie"));
                if (login2.status != 303) {
                    throw std::runtime_error("login_user: re-login failed for " + username);
                }
                return cookie_from_set_cookie(login2.header("Set-Cookie"));
            }

            std::string admin_create_user(
                std::string const & admin_session,
                std::string const & username,
                std::string const & password,
                std::string const & role)
            {
                auto const page    = http_get(port(), "/admin/users", admin_session);
                auto const csrf    = extract_hidden(page.body, "csrf");
                auto const created = http_post(
                    port(),
                    "/admin/users",
                    "username=" + urlencode(username) + "&password=" + urlencode(password) + "&role=" + role +
                        "&csrf=" + urlencode(csrf),
                    admin_session);
                REQUIRE((created.status) == (303));
                return csrf;
            }
    };

} // namespace

TEST_CASE("viewer can read but not mutate incidents or config")
{
    UsersTestSetup t;
    auto const admin = login_as_admin(t.port(), t.dir);
    t.admin_create_user(admin, "alice", "alice-long-password", "viewer");
    auto const alice = t.login_user("alice", "alice-long-password", "alice-new-long-password");

    CHECK((http_get(t.port(), "/admin/history", alice).status) == (200));
    CHECK((http_get(t.port(), "/incident/list", alice).status) == (200));
    CHECK((http_post(t.port(), "/incident/create", "service_id=web&status=down&description=x", alice).status) == (403));
    CHECK((http_get(t.port(), "/admin/config", alice).status) == (403));
    CHECK((http_get(t.port(), "/admin/users", alice).status) == (403));
}

TEST_CASE("operator can manage incidents but not configuration")
{
    UsersTestSetup t;
    auto const admin = login_as_admin(t.port(), t.dir);
    t.admin_create_user(admin, "bob", "bob-long-password-x", "operator");
    auto const bob = t.login_user("bob", "bob-long-password-x", "bob-new-long-password");

    auto const page = http_get(t.port(), "/incident/list", bob);
    auto const csrf = extract_hidden(http_get(t.port(), "/", bob).body, "csrf");
    REQUIRE_FALSE(csrf.empty());
    auto const created = http_post(
        t.port(), "/incident/create", "service_id=web&status=down&description=x&csrf=" + urlencode(csrf), bob);
    CHECK((created.status) == (200));
    CHECK((http_get(t.port(), "/admin/config", bob).status) == (403));
    CHECK((http_get(t.port(), "/admin/users", bob).status) == (403));
    (void)page;
}

TEST_CASE("user management routes require the admin role")
{
    UsersTestSetup t;
    auto const admin = login_as_admin(t.port(), t.dir);
    auto const page  = http_get(t.port(), "/admin/users", admin);
    REQUIRE((page.status) == (200));
    CHECK(page.body.find("admin") != std::string::npos);
    CHECK(page.body.find("viewer") != std::string::npos);
    auto const csrf = extract_hidden(page.body, "csrf");

    // The last admin cannot be deleted or demoted.
    auto const deleted = http_post(t.port(), "/admin/users/delete", "id=1&csrf=" + urlencode(csrf), admin);
    CHECK((deleted.status) == (400));
    auto const demoted = http_post(t.port(), "/admin/users/role", "id=1&role=viewer&csrf=" + urlencode(csrf), admin);
    CHECK((demoted.status) == (400));

    // A second admin can be added, then the first can step down.
    t.admin_create_user(admin, "carol", "carol-long-password", "admin");
    auto const promoted = http_post(t.port(), "/admin/users/role", "id=1&role=operator&csrf=" + urlencode(csrf), admin);
    CHECK((promoted.status) == (303));
}
