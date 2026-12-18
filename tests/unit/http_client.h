// Copyright 2026 Jens A. Koch.
// SPDX-License-Identifier: MIT
// This file is part of jakoch/pinghq.

#pragma once

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#include <mongoose.h>

#include "test_util.h"

struct HttpHeader
{
        std::string name;
        std::string value;
};

struct HttpResponse
{
        int status = 0;
        std::string content_type;
        std::string body;
        std::string allow_header;
        std::vector<HttpHeader> headers;

        // First value for the named header (case-insensitive), or "" when absent.
        std::string header(std::string_view name) const;
};

namespace http_client_detail
{

    inline std::string trim(std::string_view value)
    {
        constexpr std::string_view whitespace = " \t\r\n";
        auto const first                      = value.find_first_not_of(whitespace);
        if (first == std::string_view::npos) {
            return {};
        }
        auto const last = value.find_last_not_of(whitespace);
        return std::string(value.substr(first, last - first + 1));
    }

    inline std::string lowercase(std::string_view value)
    {
        std::string result(value);
        std::transform(result.begin(), result.end(), result.begin(), [](char ch) {
            return (ch >= 'A' && ch <= 'Z') ? static_cast<char>(ch - 'A' + 'a') : ch;
        });
        return result;
    }

    struct ClientContext
    {
            HttpResponse response;
            bool done = false;
            std::string method;
            std::string path;
            std::string body;
            std::string cookie;
            std::string content_type;
            std::string extra_headers;
    };

    inline void client_event(struct mg_connection* c, int ev, void* ev_data)
    {
        auto* ctx = static_cast<ClientContext*>(c->fn_data);
        if (ctx == nullptr) {
            return;
        }
        switch (ev) {
        case MG_EV_CONNECT: {
            std::string request = ctx->method + " " + ctx->path +
                                  " HTTP/1.1\r\n"
                                  "Host: 127.0.0.1\r\n"
                                  "Connection: close\r\n";
            if (!ctx->content_type.empty()) {
                request += "Content-Type: " + ctx->content_type + "\r\n";
            }
            if (!ctx->cookie.empty()) {
                request += "Cookie: " + ctx->cookie + "\r\n";
            }
            request += ctx->extra_headers;
            request += "Content-Length: " + std::to_string(ctx->body.size()) + "\r\n\r\n";
            request += ctx->body;
            (void)mg_send(c, request.data(), request.size());
            break;
        }
        case MG_EV_HTTP_MSG: {
            auto* hm             = static_cast<mg_http_message*>(ev_data);
            ctx->response.status = mg_http_status(hm);
            std::string_view const head(hm->head.buf, hm->head.len);
            std::size_t pos = 0;
            while (pos < head.size()) {
                auto const end  = head.find("\r\n", pos);
                auto const line = head.substr(pos, end == std::string_view::npos ? std::string_view::npos : end - pos);
                if (line.empty()) {
                    break;
                }
                if (auto const colon = line.find(':'); colon != std::string_view::npos) {
                    std::string name          = trim(line.substr(0, colon));
                    std::string value         = trim(line.substr(colon + 1));
                    std::string const lowered = lowercase(name);
                    if (lowered == "content-type") {
                        ctx->response.content_type = value;
                    } else if (lowered == "allow") {
                        ctx->response.allow_header = value;
                    }
                    ctx->response.headers.push_back(HttpHeader{std::move(name), std::move(value)});
                }
                if (end == std::string_view::npos) {
                    break;
                }
                pos = end + 2;
            }
            if (hm->body.len > 0) {
                ctx->response.body.assign(hm->body.buf, hm->body.len);
            }
            ctx->done = true;
            break;
        }
        case MG_EV_CLOSE:
        case MG_EV_ERROR:
            ctx->done = true;
            break;
        default:
            break;
        }
    }

    // login_as_admin() records the session's CSRF token here, keyed by the cookie
    // it returns. csrf_of() then lets callers submit that hidden field without the
    // CSRF token ever having to travel in a cookie.
    inline std::unordered_map<std::string, std::string>& csrf_cache()
    {
        static auto* cache = new std::unordered_map<std::string, std::string>();
        return *cache;
    }

} // namespace http_client_detail

inline std::string HttpResponse::header(std::string_view name) const
{
    std::string const wanted = http_client_detail::lowercase(name);
    auto const it            = std::find_if(headers.begin(), headers.end(), [&wanted](auto const & h) {
        return http_client_detail::lowercase(h.name) == wanted;
    });
    if (it != headers.end()) {
        return it->value;
    }
    return {};
}

// Generic request used by http_get/http_post and by tests that need an
// unsupported method (to observe the server's 405/Allow behaviour).
inline HttpResponse http_request(
    uint16_t port,
    std::string const & path,
    std::string const & method,
    std::string const & body          = "",
    std::string const & cookie        = "",
    std::string const & content_type  = "",
    std::string const & extra_headers = "")
{
    http_client_detail::ClientContext ctx;
    ctx.method        = method;
    ctx.path          = path;
    ctx.body          = body;
    ctx.cookie        = cookie;
    ctx.content_type  = content_type;
    ctx.extra_headers = extra_headers;

    mg_mgr mgr;
    mg_mgr_init(&mgr);
    std::string const url = "http://127.0.0.1:" + std::to_string(port);
    if (mg_http_connect(&mgr, url.c_str(), &http_client_detail::client_event, &ctx) != nullptr) {
        auto const deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while (!ctx.done && std::chrono::steady_clock::now() < deadline) {
            mg_mgr_poll(&mgr, 100);
        }
    }
    mg_mgr_free(&mgr);
    return ctx.response;
}

inline HttpResponse http_get(uint16_t port, std::string const & path, std::string const & cookie = "")
{
    return http_request(port, path, "GET", "", cookie);
}

inline HttpResponse http_post(
    uint16_t port, std::string const & path, std::string const & body, std::string const & cookie = "")
{
    return http_request(port, path, "POST", body, cookie, "application/x-www-form-urlencoded");
}

// Percent-encode everything outside the RFC 3986 unreserved set.
inline std::string urlencode(std::string_view value)
{
    constexpr char digits[] = "0123456789ABCDEF";
    std::string encoded;
    encoded.reserve(value.size());
    for (char const raw : value) {
        auto const ch = static_cast<unsigned char>(raw);
        if ((ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') || ch == '-' ||
            ch == '_' || ch == '.' || ch == '~') {
            encoded.push_back(raw);
        } else {
            encoded.push_back('%');
            encoded.push_back(digits[ch >> 4]);
            encoded.push_back(digits[ch & 0x0FU]);
        }
    }
    return encoded;
}

// Reads value="..." from the first tag containing name="..." in an HTML form.
inline std::string extract_hidden(std::string_view body, std::string_view name)
{
    std::string const needle = "name=\"" + std::string(name) + "\"";
    auto const field         = body.find(needle);
    if (field == std::string_view::npos) {
        return {};
    }
    auto const value = body.find("value=\"", field + needle.size());
    if (value == std::string_view::npos || value - field > needle.size() + 64) {
        return {};
    }
    auto const start = value + 7;
    auto const end   = body.find('"', start);
    if (end == std::string_view::npos) {
        return {};
    }
    return std::string(body.substr(start, end - start));
}

// Normalises a Set-Cookie header value into a Cookie header the test client can
// send back. Attributes are retained (tests assert on HttpOnly/SameSite) but
// the leading "Set-Cookie:" label is removed when a raw header line is passed.
inline std::string cookie_from_set_cookie(std::string_view header)
{
    constexpr std::string_view label = "Set-Cookie:";
    if (http_client_detail::lowercase(header.substr(0, label.size())) == http_client_detail::lowercase(label)) {
        header.remove_prefix(label.size());
    }
    return http_client_detail::trim(header);
}

inline std::string csrf_of(std::string_view cookie)
{
    auto const & cache = http_client_detail::csrf_cache();
    auto const it      = cache.find(std::string(cookie));
    return it == cache.end() ? std::string{} : it->second;
}

// Full provisioning flow: bootstrap login, forced first password change,
// second login with the new password, and (by default) the step-up
// re-verification that sensitive operations require. Returns that final
// session cookie and caches the session CSRF token for csrf_of().
// Pass verify=false when the test is about the step-up gate itself.
inline std::string login_as_admin(uint16_t port, std::filesystem::path const & data_dir, bool verify = true)
{
    constexpr std::string_view kNewPassword = "a-very-long-new-password";

    auto form = http_get(port, "/login");
    if (form.status != 200) {
        throw std::runtime_error("login_as_admin: cannot load login form");
    }
    auto const nonce_cookie = form.header("Set-Cookie");
    auto const nonce        = extract_hidden(form.body, "csrf");
    auto const password     = read_text(data_dir / "initial_admin_password");

    auto login =
        http_post(port, "/login", "username=admin&password=" + urlencode(password) + "&csrf=" + nonce, nonce_cookie);
    if (login.status != 303) {
        throw std::runtime_error("login_as_admin: bootstrap login failed");
    }
    auto const session = cookie_from_set_cookie(login.header("Set-Cookie"));

    auto change_form = http_get(port, "/admin/password", session);
    if (change_form.status != 200) {
        throw std::runtime_error("login_as_admin: cannot load password form");
    }
    auto changed = http_post(
        port,
        "/admin/password",
        "current_password=" + urlencode(password) + "&new_password=" + std::string(kNewPassword) +
            "&csrf=" + extract_hidden(change_form.body, "csrf"),
        session);
    if (changed.status != 303) {
        throw std::runtime_error("login_as_admin: password change failed");
    }

    auto form2  = http_get(port, "/login");
    auto login2 = http_post(
        port,
        "/login",
        "username=admin&password=" + std::string(kNewPassword) + "&csrf=" + extract_hidden(form2.body, "csrf"),
        form2.header("Set-Cookie"));
    if (login2.status != 303) {
        throw std::runtime_error("login_as_admin: login with new password failed");
    }
    auto const cookie                        = cookie_from_set_cookie(login2.header("Set-Cookie"));
    auto password_form                       = http_get(port, "/admin/password", cookie);
    http_client_detail::csrf_cache()[cookie] = extract_hidden(password_form.body, "csrf");
    if (verify) {
        auto const reverified = http_post(
            port,
            "/admin/reverify",
            "password=" + urlencode(std::string(kNewPassword)) + "&csrf=" + http_client_detail::csrf_cache()[cookie],
            cookie);
        if (reverified.status != 303) {
            throw std::runtime_error("login_as_admin: step-up verification failed");
        }
    }
    return cookie;
}
