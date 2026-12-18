// Copyright 2025-2026 Jens A. Koch.
// SPDX-License-Identifier: MIT
// This file is part of jakoch/pinghq.

#include "WebServer.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <exception>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <regex>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include <fmt/format.h>
#include <mongoose.h>
#include <simdjson.h>

#include "core/analytics/Analytics.h"
#include "core/auth/AuthManager.h"
#include "core/auth/OidcHelper.h"
#include "core/config/Config.h"
#include "core/config/Service.h"
#include "core/history/CheckHistoryStore.h"
#include "core/incident/IncidentManager.h"
#include "core/log/SecurityLog.h"
#include "core/os/VarargsShims.h"
#include "core/status/MetricsRenderer.h"
#include "core/status/StatusRenderer.h"
#include "core/web/UiStyles.h"

#ifdef _WIN32
// clang-format off
    // windows.h must be included before bcrypt.h (it defines NTSTATUS etc.).
    #include <windows.h>

    #include <bcrypt.h>
// clang-format on
#else
    #include <fcntl.h>
    #include <sys/types.h>
    #include <unistd.h>
#endif

namespace
{

    namespace fs = std::filesystem;

    std::string_view as_view(mg_str const & text)
    {
        return text.buf == nullptr ? std::string_view{} : std::string_view(text.buf, text.len);
    }

    constexpr std::size_t kMaxFormBytes = 8 * 1024;
    // Bounds on the unauthenticated OIDC flow so it cannot exhaust memory.
    constexpr std::size_t kMaxOidcStates            = 128;
    constexpr std::size_t kMaxOidcPendingJobs       = 64;
    constexpr int kOidcWorkerCount                  = 2;
    constexpr std::string_view kSessionCookie       = "pinghq_session";
    constexpr std::string_view kSecureSessionCookie = "__Host-pinghq_session";
    constexpr std::string_view kLoginNonceCookie    = "pinghq_login_nonce";
    constexpr std::string_view kFormContentType     = "application/x-www-form-urlencoded";

    // Every response carries nosniff, including errors and static assets.
    // Dynamic responses are never stored by caches or browsers; static assets
    // keep their own (cacheable) headers.
    constexpr char const * kHtmlHeaders =
        "Content-Type: text/html; charset=utf-8\r\n"
        "X-Content-Type-Options: nosniff\r\n"
        "Cache-Control: no-store\r\n";
    constexpr char const * kJsonHeaders =
        "Content-Type: application/json; charset=utf-8\r\n"
        "X-Content-Type-Options: nosniff\r\n"
        "Cache-Control: no-store\r\n";
    constexpr char const * kTextHeaders =
        "Content-Type: text/plain; charset=utf-8\r\n"
        "X-Content-Type-Options: nosniff\r\n"
        "Cache-Control: no-store\r\n";
    constexpr char const * kMetricsHeaders =
        "Content-Type: text/plain; version=0.0.4; charset=utf-8\r\n"
        "X-Content-Type-Options: nosniff\r\n"
        "Cache-Control: no-store\r\n";
    constexpr std::string_view kAssetsPrefix = "/assets/";

    struct MimeEntry
    {
            std::string_view extension;
            std::string_view content_type;
    };

    constexpr std::array<MimeEntry, 9> kMimeTypes = {
        MimeEntry{.extension = ".css", .content_type = "text/css; charset=utf-8"},
        MimeEntry{.extension = ".js", .content_type = "application/javascript; charset=utf-8"},
        MimeEntry{.extension = ".png", .content_type = "image/png"},
        MimeEntry{.extension = ".jpg", .content_type = "image/jpeg"},
        MimeEntry{.extension = ".jpeg", .content_type = "image/jpeg"},
        MimeEntry{.extension = ".gif", .content_type = "image/gif"},
        MimeEntry{.extension = ".svg", .content_type = "image/svg+xml"},
        MimeEntry{.extension = ".ico", .content_type = "image/x-icon"},
        MimeEntry{.extension = ".webp", .content_type = "image/webp"},
    };

    struct Asset
    {
            std::string body;
            std::string content_type;
    };

    std::string to_lower_ascii(std::string_view text)
    {
        std::string result(text);
        std::ranges::transform(result, result.begin(), [](unsigned char ch) {
            return static_cast<char>(std::tolower(ch));
        });
        return result;
    }

    std::string_view mime_for(std::string_view extension)
    {
        auto const it = std::ranges::find_if(kMimeTypes, [&extension](MimeEntry const & entry) {
            return extension == entry.extension;
        });
        return it != std::ranges::end(kMimeTypes) ? it->content_type : std::string_view{};
    }

    // form=0: decode %XX only, leaving '+' untouched (it is a literal in paths).
    std::string decode_path(std::string_view encoded)
    {
        std::vector<char> buffer(encoded.size() + 1, '\0');
        int const length = mg_url_decode(encoded.data(), encoded.size(), buffer.data(), buffer.size(), 0);
        if (length < 0) {
            return {};
        }
        return {buffer.data(), static_cast<std::size_t>(length)};
    }

    bool has_drive_letter(std::string const & name)
    {
        return name.size() >= 2 && (std::isalpha(static_cast<unsigned char>(name.at(0))) != 0) && name.at(1) == ':';
    }

    bool is_within(fs::path const & root, fs::path const & candidate)
    {
        auto root_part      = root.begin();
        auto candidate_part = candidate.begin();
        for (; root_part != root.end(); ++root_part, ++candidate_part) {
            if (candidate_part == candidate.end() || *candidate_part != *root_part) {
                return false;
            }
        }
        return true;
    }

    // Reject VCS metadata and dotfile components anywhere in a decoded relative
    // path, including nested paths such as "sub/.git/config".
    bool has_denied_component(std::string_view name)
    {
        for (std::size_t begin = 0;;) {
            auto const end = name.find('/', begin);
            auto const component =
                name.substr(begin, end == std::string_view::npos ? std::string_view::npos : end - begin);
            // The explicit VCS names are redundant with the leading-dot check, but
            // are kept for self-documenting intent: these are the primary targets.
            if (component == ".git" || component == ".svn" || component == ".hg" ||
                (!component.empty() && component.front() == '.')) {
                return true;
            }
            if (end == std::string_view::npos) {
                return false;
            }
            begin = end + 1;
        }
    }

    // Returns false for anything that is not a regular, allow-listed file beneath
    // static_dir. Canonicalization also rejects symlinks pointing outside the root.
    bool load_asset(std::string const & static_dir, std::string_view encoded_name, Asset& asset)
    {
        if (static_dir.empty()) {
            return false;
        }

        std::string const name = decode_path(encoded_name);
        if (has_denied_component(name)) {
            return false;
        }
        if (name.empty() || name.find("..") != std::string::npos || name.front() == '/' ||
            name.find('\\') != std::string::npos || has_drive_letter(name)) {
            return false;
        }
        if (!std::ranges::all_of(name, [](char raw) {
                auto const ch = static_cast<unsigned char>(raw);
                return ch >= 0x20 && ch != 0x7f;
            })) {
            return false;
        }

        std::string_view const mime = mime_for(to_lower_ascii(fs::path(name).extension().string()));
        if (mime.empty()) {
            return false;
        }

        std::error_code ec;
        fs::path const root = fs::weakly_canonical(fs::path(static_dir), ec);
        if (ec || !fs::is_directory(root, ec) || ec) {
            return false;
        }
        fs::path const file = fs::weakly_canonical(root / fs::path(name), ec);
        if (ec || !is_within(root, file) || !fs::is_regular_file(file, ec) || ec) {
            return false;
        }

        std::ifstream input(file, std::ios::binary);
        if (!input) {
            return false;
        }
        asset.body.assign(std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>());
        if (input.bad()) {
            return false;
        }
        asset.content_type.assign(mime);
        return true;
    }

    // Constant-time for equal-length inputs: either all bytes are compared or the
    // only early exit is the public length check.
    bool constant_time_equals(std::string_view left, std::string_view right)
    {
        if (left.size() != right.size()) {
            return false;
        }
        unsigned char difference = 0;
        for (std::size_t i = 0; i < left.size(); ++i) {
            difference |= static_cast<unsigned char>(left.at(i)) ^ static_cast<unsigned char>(right.at(i));
        }
        return difference == 0;
    }

    int hex_value(char ch)
    {
        if (ch >= '0' && ch <= '9') {
            return ch - '0';
        }
        if (ch >= 'a' && ch <= 'f') {
            return ch - 'a' + 10;
        }
        if (ch >= 'A' && ch <= 'F') {
            return ch - 'A' + 10;
        }
        return -1;
    }

    // Form decoding is a single pass: '+' becomes a space and each %XX becomes its
    // byte. A malformed escape rejects the whole request instead of being passed
    // on.
    bool decode_form_value(std::string_view encoded, std::string& decoded)
    {
        decoded.clear();
        decoded.reserve(encoded.size());
        for (std::size_t i = 0; i < encoded.size(); ++i) {
            char const ch = encoded.at(i);
            if (ch == '+') {
                decoded.push_back(' ');
            } else if (ch == '%') {
                if (i + 2 >= encoded.size()) {
                    return false;
                }
                int const high = hex_value(encoded.at(i + 1));
                int const low  = hex_value(encoded.at(i + 2));
                if (high < 0 || low < 0) {
                    return false;
                }
                decoded.push_back(static_cast<char>((high << 4) | low));
                i += 2;
            } else {
                decoded.push_back(ch);
            }
        }
        return true;
    }

    using FormParams = std::map<std::string, std::string>;

    enum class FormResult : std::uint8_t
    {
        Ok,
        TooLarge,
        Invalid
    };

    FormResult parse_form(std::string_view body, FormParams& params)
    {
        if (body.size() > kMaxFormBytes) {
            return FormResult::TooLarge;
        }
        std::size_t pos = 0;
        while (pos < body.size()) {
            auto const end  = body.find('&', pos);
            auto const pair = body.substr(pos, end == std::string_view::npos ? std::string_view::npos : end - pos);
            if (!pair.empty()) {
                auto const equals = pair.find('=');
                std::string key;
                std::string value;
                if (!decode_form_value(pair.substr(0, equals), key) ||
                    !decode_form_value(
                        equals == std::string_view::npos ? std::string_view{} : pair.substr(equals + 1), value)) {
                    return FormResult::Invalid;
                }
                params[key] = value;
            }
            if (end == std::string_view::npos) {
                break;
            }
            pos = end + 1;
        }
        return FormResult::Ok;
    }

    std::string form_value(FormParams const & params, std::string_view key)
    {
        auto const it = params.find(std::string(key));
        return it == params.end() ? std::string{} : it->second;
    }

    // Mongoose splits the request target into hm->uri (path) and hm->query. Query
    // strings use the same '&key=value' and percent-encoding rules as form bodies.
    std::string query_value(std::string_view query, std::string_view key)
    {
        if (query.starts_with('?')) {
            query.remove_prefix(1);
        }
        FormParams params;
        if (parse_form(query, params) != FormResult::Ok) {
            return {};
        }
        return form_value(params, key);
    }

    bool parse_positive_int(std::string_view text, int& out)
    {
        if (text.empty()) {
            return false;
        }
        std::int64_t value = 0;
        for (char const ch : text) {
            if (ch < '0' || ch > '9') {
                return false;
            }
            value = (value * 10) + (ch - '0');
            if (value > std::numeric_limits<int>::max()) {
                return false;
            }
        }
        if (value == 0) {
            return false;
        }
        out = static_cast<int>(value);
        return true;
    }

    // Trim set matching IncidentManager's kWhitespace (" \t\n\r\f\v"), used to
    // validate trimmed description length before mutating.
    std::string_view trim_full_ws(std::string_view text)
    {
        constexpr std::string_view whitespace = " \t\n\r\f\v";
        auto const first                      = text.find_first_not_of(whitespace);
        if (first == std::string_view::npos) {
            return {};
        }
        auto const last = text.find_last_not_of(whitespace);
        return text.substr(first, last - first + 1);
    }

    std::string_view trim_view(std::string_view text)
    {
        constexpr std::string_view whitespace = " \t\r\n";
        auto const first                      = text.find_first_not_of(whitespace);
        if (first == std::string_view::npos) {
            return {};
        }
        auto const last = text.find_last_not_of(whitespace);
        return text.substr(first, last - first + 1);
    }

    // URL encode a string for query parameters
    std::string urlencode(std::string_view text)
    {
        static constexpr std::string_view hex = "0123456789ABCDEF";
        std::string result;
        result.reserve(text.size() * 3);
        for (char const ch : text) {
            unsigned char const uch = static_cast<unsigned char>(ch);
            if ((uch >= 'A' && uch <= 'Z') || (uch >= 'a' && uch <= 'z') || (uch >= '0' && uch <= '9') || uch == '-' ||
                uch == '_' || uch == '.' || uch == '~') {
                result.push_back(ch);
            } else {
                result.push_back('%');
                result.push_back(hex.at(uch >> 4));
                result.push_back(hex.at(uch & 0xF));
            }
        }
        return result;
    }

    std::string cookie_value(struct mg_http_message* hm, std::string_view name)
    {
        mg_str const * header = mg_http_get_header(hm, "Cookie");
        if (header == nullptr) {
            return {};
        }
        std::string_view const all = as_view(*header);
        std::size_t pos            = 0;
        while (pos < all.size()) {
            auto const end = all.find(';', pos);
            auto const pair =
                trim_view(all.substr(pos, end == std::string_view::npos ? std::string_view::npos : end - pos));
            auto const equals = pair.find('=');
            if (equals != std::string_view::npos && trim_view(pair.substr(0, equals)) == name) {
                return std::string(trim_view(pair.substr(equals + 1)));
            }
            if (end == std::string_view::npos) {
                break;
            }
            pos = end + 1;
        }
        return {};
    }

    // IP only, from mongoose's peer address. Forwarded-* headers are never trusted.
    bool parse_ipv4(std::string_view text, std::uint32_t& out)
    {
        std::uint32_t address = 0;
        int octets            = 0;
        std::size_t start     = 0;
        while (start <= text.size() && octets < 4) {
            auto const end = text.find('.', start);
            std::string_view const part =
                text.substr(start, end == std::string_view::npos ? std::string_view::npos : end - start);
            if (part.empty() || part.size() > 3) {
                return false;
            }
            int value = 0;
            for (char const ch : part) {
                if (ch < '0' || ch > '9') {
                    return false;
                }
                value = (value * 10) + (ch - '0');
            }
            if (value > 255) {
                return false;
            }
            address = (address << 8) | static_cast<std::uint32_t>(value);
            ++octets;
            if (end == std::string_view::npos) {
                start = text.size();
                break;
            }
            start = end + 1;
        }
        if (octets != 4 || start < text.size()) {
            return false;
        }
        out = address;
        return true;
    }

    bool ipv4_in_cidrs(std::string_view ip, std::vector<std::string> const & cidrs)
    {
        std::uint32_t address = 0;
        if (cidrs.empty() || !parse_ipv4(ip, address)) {
            return false;
        }
        return std::ranges::any_of(cidrs, [address](std::string const & cidr) {
            auto const slash = cidr.find('/');
            if (slash == std::string::npos) {
                return false;
            }
            std::uint32_t network = 0;
            if (!parse_ipv4(std::string_view(cidr).substr(0, slash), network)) {
                return false;
            }
            auto const prefix = static_cast<unsigned>(std::stoul(cidr.substr(slash + 1)));
            if (prefix > 32) {
                return false;
            }
            std::uint32_t const mask = prefix == 0 ? 0 : 0xFFFFFFFFU << (32U - prefix);
            return (address & mask) == (network & mask);
        });
    }

    bool valid_host_header(std::string_view host)
    {
        if (host.empty() || host.size() > 255) {
            return false;
        }
        return std::ranges::all_of(host, [](char ch) {
            return (ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') || ch == '.' ||
                   ch == '-' || ch == ':' || ch == '[' || ch == ']' || ch == '_';
        });
    }

    std::string remote_ip(const struct mg_connection* c)
    {
        if (!c->rem.is_ip6) {
            return std::to_string(c->rem.addr.ip[0]) + "." + std::to_string(c->rem.addr.ip[1]) + "." +
                   std::to_string(c->rem.addr.ip[2]) + "." + std::to_string(c->rem.addr.ip[3]);
        }
        std::string result;
        for (std::size_t i = 0; i < 16; i += 2) {
            if (!result.empty()) {
                result.push_back(':');
            }
            unsigned const value              = (static_cast<unsigned>(c->rem.addr.ip[i]) << 8) | c->rem.addr.ip[i + 1];
            constexpr std::string_view digits = "0123456789abcdef";
            result.push_back(digits.at((value >> 12) & 0x0FU));
            result.push_back(digits.at((value >> 8) & 0x0FU));
            result.push_back(digits.at((value >> 4) & 0x0FU));
            result.push_back(digits.at(value & 0x0FU));
        }
        return result;
    }

    std::string random_hex(std::size_t count)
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
        constexpr std::string_view digits = "0123456789abcdef";
        std::string result;
        result.reserve(bytes.size() * 2);
        for (unsigned char const byte : bytes) {
            result.push_back(digits.at(byte >> 4));
            result.push_back(digits.at(byte & 0x0FU));
        }
        return result;
    }

    std::string html_escape(std::string_view text)
    {
        std::string escaped;
        escaped.reserve(text.size());
        for (char const ch : text) {
            switch (ch) {
            case '&':
                escaped += "&amp;";
                break;
            case '<':
                escaped += "&lt;";
                break;
            case '>':
                escaped += "&gt;";
                break;
            case '"':
                escaped += "&quot;";
                break;
            case '\'':
                escaped += "&#39;";
                break;
            default:
                escaped.push_back(ch);
                break;
            }
        }
        return escaped;
    }

    // JSON needs syntax and control bytes escaped; UTF-8 passes through as-is.
    // Mirrors the escaping used by StatusRenderer::render_json.
    std::string json_escape(std::string_view text)
    {
        std::string out;
        out.reserve(text.size());
        for (char const ch : text) {
            auto const byte = static_cast<unsigned char>(ch);
            switch (byte) {
            case '"':
                out += "\\\"";
                break;
            case '\\':
                out += "\\\\";
                break;
            case '\b':
                out += "\\b";
                break;
            case '\f':
                out += "\\f";
                break;
            case '\n':
                out += "\\n";
                break;
            case '\r':
                out += "\\r";
                break;
            case '\t':
                out += "\\t";
                break;
            default:
                if (byte < 0x20) {
                    out += fmt::format("\\u{:04x}", static_cast<unsigned int>(byte));
                } else {
                    out.push_back(ch);
                }
                break;
            }
        }
        return out;
    }

    // Consistent v1 error object: {"error": {"code", "message", "status"}}.
    // `code` is stable snake_case; `message` is safe (no internals leaked).
    std::string json_error(int status, std::string_view code, std::string_view message)
    {
        return std::string(R"({"error":{"code":")") + json_escape(code) + R"(","message":")" + json_escape(message) +
               R"(","status":)" + std::to_string(status) + "}}";
    }

    // v1 mutations require Content-Type: application/json (parameters allowed,
    // e.g. "; charset=utf-8"); the media type itself is matched case-insensitively.
    bool v1_json_content_type(struct mg_http_message* hm)
    {
        mg_str const * content_type = mg_http_get_header(hm, "Content-Type");
        if (content_type == nullptr) {
            return false;
        }
        std::string const lowered = to_lower_ascii(as_view(*content_type));
        std::string_view media    = trim_view(lowered);
        auto const semi           = media.find(';');
        if (semi != std::string_view::npos) {
            media = trim_view(media.substr(0, semi));
        }
        return media == "application/json";
    }

    // CSRF dual source: X-CSRF-Token header OR `csrf` JSON field; every
    // provided source is compared in constant time against the session token.
    // Both present and disagreeing -> reject; nothing provided -> reject.
    bool resolve_csrf(
        struct mg_http_message* hm, bool json_csrf_present, std::string_view json_csrf, std::string_view session_csrf)
    {
        if (session_csrf.empty()) {
            return false;
        }
        bool provided         = false;
        mg_str const * header = mg_http_get_header(hm, "X-CSRF-Token");
        if (header != nullptr) {
            provided = true;
            if (!constant_time_equals(as_view(*header), session_csrf)) {
                return false;
            }
        }
        if (json_csrf_present) {
            provided = true;
            if (!constant_time_equals(json_csrf, session_csrf)) {
                return false;
            }
        }
        return provided;
    }

    // Precise v1 route matching: exact routes plus unknown /api/v1/* (JSON 404);
    // /api/v1incidents (no slash) is NOT v1.
    bool is_v1_path(std::string_view path)
    {
        return path == "/api/v1/status" || path == "/api/v1/incidents" || path.starts_with("/api/v1/incidents/") ||
               path.starts_with("/api/v1/");
    }

    // One incident object; shared by incidents_json and the v1 get-by-id route.
    std::string incident_json(IncidentSnapshot const & incident)
    {
        std::string out = "{\"id\": " + std::to_string(incident.id) + R"(, "service_id": ")" +
                          json_escape(incident.service_id) + R"(", "status": ")" + json_escape(incident.status) +
                          R"(", "description": ")" + json_escape(incident.description) + R"(", "opened_at": ")" +
                          json_escape(incident.opened_at) + R"(", "closed_at": )";
        if (incident.closed_at.empty()) {
            out += "null";
        } else {
            out += "\"" + json_escape(incident.closed_at) + "\"";
        }
        out += ", \"events\": [";
        bool first_event = true;
        for (auto const & event : incident.events) {
            if (!first_event) {
                out += ", ";
            }
            first_event = false;
            out += "{\"id\": " + std::to_string(event.id) + R"(, "kind": ")" + json_escape(event.kind) +
                   R"(", "message": ")" + json_escape(event.message) + R"(", "created_at": ")" +
                   json_escape(event.created_at) + "\"}";
        }
        out += "]";
        out += "}";
        return out;
    }

    std::string incidents_json(std::vector<IncidentSnapshot> const & incidents)
    {
        std::string out = "[";
        bool first      = true;
        for (auto const & incident : incidents) {
            if (!first) {
                out += ", ";
            }
            first = false;
            out += incident_json(incident);
        }
        out += "]";
        return out;
    }

    std::string session_cookie_header(bool secure, std::string_view token, int max_age)
    {
        std::string header = "Set-Cookie: ";
        header += secure ? kSecureSessionCookie : kSessionCookie;
        header += "=";
        header += token;
        header += "; HttpOnly; SameSite=Strict; Path=/; Max-Age=";
        header += std::to_string(max_age);
        if (secure) {
            header += "; Secure";
        }
        header += "\r\n";
        return header;
    }

    std::string nonce_cookie_header(std::string_view nonce, bool clear = false)
    {
        std::string header = "Set-Cookie: " + std::string(kLoginNonceCookie) + "=";
        header += clear ? "" : nonce;
        header += "; HttpOnly; SameSite=Strict; Path=/";
        if (clear) {
            header += "; Max-Age=0";
        }
        header += "\r\n";
        return header;
    }

    // One security event; SecurityLog sanitizes and caps every field.
    void auth_log(
        char const * event, char const * outcome, std::string_view actor, std::string_view ip, std::string_view detail)
    {
        log_security_event(SecurityEvent{event, outcome, actor, ip, detail});
    }

    std::string username_of(AuthManager& auth, int user_id)
    {
        auto const users = auth.list_users();
        auto const it    = std::ranges::find_if(users, [user_id](UserInfo const & user) {
            return user.id == user_id;
        });
        if (it != users.end()) {
            return it->username;
        }
        return "user#" + std::to_string(user_id);
    }

    // Small pulse mark shared by the public, auth and admin shells.
    std::string brand_mark()
    {
        return R"(<span class="brand-mark" aria-hidden="true"><svg viewBox="0 0 24 24" fill="none" )"
               R"(stroke="currentColor" stroke-width="2" stroke-linecap="round" stroke-linejoin="round">)"
               R"(<path d="M3 13h3l2-5 3 9 2-6h3"/><path d="M19 13h2"/></svg></span>)";
    }

    std::string nav_link(std::string_view href, std::string_view label, std::string_view active, std::string_view key)
    {
        std::string html = "<a class=\"nav-link\" href=\"" + html_escape(href) + "\"";
        if (active == key) {
            html += " aria-current=\"page\"";
        }
        html += ">" + html_escape(label) + "</a>\n";
        return html;
    }

    // Shared admin shell: skip link, grouped sidebar, main content column.
    std::string page_start(std::string_view title, std::string_view active, std::string_view csrf)
    {
        std::string html =
            "<!doctype html><html lang=\"en\"><head><meta charset=\"utf-8\">"
            "<meta name=\"viewport\" content=\"width=device-width, initial-scale=1\">"
            "<title>" +
            html_escape(title) + " &middot; pinghq</title></head><body>";
        html += "<a class=\"skip-link\" href=\"#main\">Skip to content</a>";
        html += "<div class=\"app-shell\"><aside class=\"sidebar\" aria-label=\"Admin navigation\">";
        html += "<div class=\"sidebar-top\"><a class=\"brand\" href=\"/admin/config\">" + brand_mark() +
                "<span>pinghq</span></a>"
                "<button type=\"button\" class=\"nav-toggle\" aria-expanded=\"false\" aria-controls=\"admin-nav\" "
                "data-nav-toggle>Menu</button></div>";
        html += "<div class=\"sidebar-nav\" id=\"admin-nav\">";
        html += "<div class=\"nav-group\"><div class=\"nav-group-label\">Monitor</div>";
        html += nav_link("/admin/config", "Overview", active, "overview");
        html += nav_link("/admin/config/services", "Services", active, "services");
        html += nav_link("/admin/history", "Check history", active, "history");
        html += nav_link("/admin/analytics", "Analytics", active, "analytics");
        html += "</div>";
        html += "<div class=\"nav-group\"><div class=\"nav-group-label\">Configuration</div>";
        html += nav_link("/admin/config/web", "Web server", active, "web");
        html += nav_link("/admin/config/alerts", "Alerts", active, "alerts");
        html += nav_link("/admin/config/flap", "Flap detection", active, "flap");
        html += nav_link("/admin/config/history", "History retention", active, "history-settings");
        html += "</div>";
        html += "<div class=\"nav-group\"><div class=\"nav-group-label\">Access</div>";
        html += nav_link("/admin/users", "Users & roles", active, "users");
        html += nav_link("/admin/identities", "Admin identities", active, "identities");
        html += nav_link("/admin/password", "Account security", active, "account");
        html += "</div>";
        html += "<div class=\"sidebar-footer\">";
        html += "<a class=\"nav-link\" href=\"/\">Public status page</a>";
        html +=
            "<form method=\"post\" action=\"/logout\" class=\"inline-form\">"
            "<input type=\"hidden\" name=\"csrf\" value=\"" +
            html_escape(csrf) +
            "\">"
            "<button type=\"submit\" class=\"button button-sm\">Sign out</button></form>";
        html += "</div></div></aside><main class=\"app-main\" id=\"main\"><div class=\"content\">";
        return html;
    }

    std::string page_end()
    {
        return "</div></main></div></body></html>";
    }

    // Page header with a small eyebrow, title, description and optional actions.
    std::string page_header(
        std::string_view eyebrow, std::string_view title, std::string_view subtitle, std::string_view actions = {})
    {
        std::string html = "<header class=\"page-header\"><div>";
        if (!eyebrow.empty()) {
            html += "<div class=\"eyebrow\">" + html_escape(eyebrow) + "</div>";
        }
        html += "<h1>" + html_escape(title) + "</h1>";
        if (!subtitle.empty()) {
            html += "<p class=\"page-subtitle\">" + html_escape(subtitle) + "</p>";
        }
        html += "</div>";
        if (!actions.empty()) {
            html += "<div class=\"page-actions\">" + std::string(actions) + "</div>";
        }
        html += "</header>";
        return html;
    }

    std::string login_page(std::string_view nonce, Config const & config)
    {
        std::string html =
            "<!doctype html><html lang=\"en\"><head><meta charset=\"utf-8\">"
            "<meta name=\"viewport\" content=\"width=device-width, initial-scale=1\">"
            "<title>Sign in &middot; pinghq</title>";
        // button_color is a validated hex color (Config), so it can go into a
        // CSS rule; CSP forbids style attributes, hence the classes.
        html += "<style nonce=\"" + std::string(kCspNoncePlaceholder) + "\">";
        for (std::size_t i = 0; i < config.auth.oidc_providers.size(); ++i) {
            auto const & color = config.auth.oidc_providers.at(i).button_color;
            if (!color.empty()) {
                html += ".oidc-provider-" + std::to_string(i) + " { background: " + color + "; color: #fff; }";
            }
        }
        html += "</style></head><body class=\"auth-body\"><main class=\"auth-card\">";
        html += "<a class=\"auth-brand\" href=\"/\">" + brand_mark() + "<span>pinghq</span></a>";
        html += "<h1>Sign in</h1><p class=\"auth-subtitle\">Sign in to manage monitoring, alerts and incidents.</p>";
        html += "<form method=\"post\" action=\"/login\" class=\"auth-form\">";
        html += "<input type=\"hidden\" name=\"csrf\" value=\"" + html_escape(nonce) + "\">";
        html +=
            "<div class=\"field\"><label for=\"login-username\">Username</label>"
            "<input id=\"login-username\" type=\"text\" name=\"username\" value=\"admin\" "
            "autocomplete=\"username\" required></div>";
        html +=
            "<div class=\"field\"><label for=\"login-password\">Password</label>"
            "<input id=\"login-password\" type=\"password\" name=\"password\" "
            "autocomplete=\"current-password\" required></div>";
        html += "<button type=\"submit\" class=\"button button-primary button-full\">Sign in</button></form>";
        // Local login remains available as the break-glass mechanism.
        if (!config.auth.oidc_providers.empty()) {
            html += "<div class=\"auth-divider\">or continue with</div>";
        }
        for (std::size_t i = 0; i < config.auth.oidc_providers.size(); ++i) {
            auto const & provider = config.auth.oidc_providers.at(i);
            std::string const text =
                provider.button_text.empty() ? "Login with " + provider.name : provider.button_text;
            html += R"(<a class="oidc-login oidc-provider-)" + std::to_string(i) +
                    "\" href=\"/login/oidc?provider=" + urlencode(provider.name) + "\">" + html_escape(text) + "</a>";
        }
        html += "</main></body></html>";
        return html;
    }

    // Only local absolute paths are valid redirect targets: no scheme, no
    // protocol-relative host, no backslashes and no control characters that
    // could split the Location header.
    std::string sanitize_next(std::string_view next)
    {
        if (next.empty() || next.front() != '/' || next.starts_with("//") || next.contains('\\') ||
            next.contains(':') || std::ranges::any_of(next, [](char raw) {
                auto const ch = static_cast<unsigned char>(raw);
                return ch < 0x20 || ch == 0x7f;
            })) {
            return "/admin/config";
        }
        return std::string(next);
    }

    std::string reverify_page(std::string_view csrf, std::string_view next, std::string_view error)
    {
        std::string html =
            "<!doctype html><html lang=\"en\"><head><meta charset=\"utf-8\">"
            "<meta name=\"viewport\" content=\"width=device-width, initial-scale=1\">"
            "<title>Verify identity &middot; pinghq</title></head><body class=\"auth-body\">";
        html += "<main class=\"auth-card\">";
        html += "<a class=\"auth-brand\" href=\"/admin/config\">" + brand_mark() + "<span>pinghq</span></a>";
        html += "<h1>Verify your identity</h1>";
        html += "<p class=\"auth-subtitle\">Confirm your password before making this change.</p>";
        if (!error.empty()) {
            html += "<div class=\"alert alert-error\" role=\"alert\">" + html_escape(error) + "</div>";
        }
        html += "<form method=\"post\" action=\"/admin/reverify\" class=\"auth-form\">";
        html += "<input type=\"hidden\" name=\"csrf\" value=\"" + html_escape(csrf) + "\">";
        html += "<input type=\"hidden\" name=\"next\" value=\"" + html_escape(next) + "\">";
        html +=
            "<div class=\"field\"><label for=\"reverify-password\">Password</label>"
            "<input id=\"reverify-password\" type=\"password\" name=\"password\" "
            "autocomplete=\"current-password\" required></div>";
        html += "<button type=\"submit\" class=\"button button-primary button-full\">Verify</button></form>";
        html += "</main></body></html>";
        return html;
    }

    std::string password_page(std::string_view csrf, std::vector<AuthManager::SessionInfo> const & sessions)
    {
        std::string html = page_start("Account security", "account", csrf);
        html += page_header(
            "Account", "Account security", "Change your password and review the sessions using this account.");
        html += "<div class=\"section-stack\">";
        html +=
            "<section class=\"panel\"><div class=\"panel-header\"><h2 class=\"panel-title\">Change password</h2>"
            "</div><div class=\"panel-body\">";
        html += "<form method=\"post\" action=\"/admin/password\">";
        html += "<input type=\"hidden\" name=\"csrf\" value=\"" + html_escape(csrf) + "\">";
        html += "<div class=\"form-grid\">";
        html +=
            "<div class=\"field\"><label for=\"current-password\">Current password</label>"
            "<input id=\"current-password\" type=\"password\" name=\"current_password\" "
            "autocomplete=\"current-password\" required></div>";
        html +=
            "<div class=\"field\"><label for=\"new-password\">New password</label>"
            "<input id=\"new-password\" type=\"password\" name=\"new_password\" "
            "autocomplete=\"new-password\" required>"
            "<p class=\"field-hint\">Use a long, unique password.</p></div>";
        html +=
            "</div><div class=\"form-actions\">"
            "<button type=\"submit\" class=\"button button-primary\">Change password</button></div></form>";
        html += "</div></section>";
        html +=
            "<section class=\"panel\"><div class=\"panel-header\"><h2 class=\"panel-title\">Active sessions</h2>"
            "<form method=\"post\" action=\"/logout\" class=\"inline-form\">"
            "<input type=\"hidden\" name=\"csrf\" value=\"" +
            html_escape(csrf) +
            "\"><button type=\"submit\" class=\"button button-sm\">Sign out</button></form>"
            "</div><div class=\"table-wrap\"><table><thead><tr><th>Created</th>"
            "<th>Expires</th><th>Status</th><th></th></tr></thead><tbody>";
        for (auto const & session : sessions) {
            html += "<tr><td class=\"mono\">" + html_escape(session.created_at) + "</td><td class=\"mono\">" +
                    html_escape(session.expires_at) + "</td><td>";
            html += session.current ? R"(<span class="badge badge-info">This session</span>)" :
                                      R"(<span class="badge badge-neutral">Active</span>)";
            html += "</td><td class=\"text-right\">";
            if (!session.current) {
                html +=
                    "<form method=\"post\" action=\"/admin/sessions/revoke\" class=\"inline-form\">"
                    "<input type=\"hidden\" name=\"id\" value=\"" +
                    std::to_string(session.id) + "\"><input type=\"hidden\" name=\"csrf\" value=\"" +
                    html_escape(csrf) +
                    "\"><button type=\"submit\" class=\"button button-sm button-danger\">Revoke</button></form>";
            }
            html += "</td></tr>";
        }
        html +=
            "</tbody></table></div><div class=\"panel-body\">"
            "<form method=\"post\" action=\"/admin/sessions/revoke-others\">"
            "<input type=\"hidden\" name=\"csrf\" value=\"" +
            html_escape(csrf) +
            "\"><button type=\"submit\" class=\"button button-danger\">Sign out all other sessions</button>"
            "</form></div></section></div>";
        html += page_end();
        return html;
    }

    std::string redirect_headers(std::string const & location, std::string const & cookies = {})
    {
        return std::string(kTextHeaders) + "Location: " + location + "\r\n" + cookies;
    }

    bool valid_history_timestamp(std::string const & text)
    {
        static std::regex const * pattern = new std::regex(R"(^\d{4}-\d{2}-\d{2}T\d{2}:\d{2}:\d{2}Z$)");
        return std::regex_match(text, *pattern);
    }

    std::string utc_iso_at(std::time_t when)
    {
        std::tm utc{};
#ifdef _WIN32
        (void)gmtime_s(&utc, &when);
#else
        (void)gmtime_r(&when, &utc);
#endif
        std::array<char, 21> buffer{};
        (void)std::strftime(buffer.data(), buffer.size(), "%Y-%m-%dT%H:%M:%SZ", &utc);
        return {buffer.data()};
    }

    std::string utc_iso_now(int offset_seconds)
    {
        auto const now = std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
        return utc_iso_at(now + offset_seconds);
    }

    // Always quoted, inner quotes doubled, and leading formula characters
    // defused so a spreadsheet does not execute check error text.
    std::string csv_field(std::string_view value)
    {
        std::string result;
        if (!value.empty() &&
            (value.front() == '=' || value.front() == '+' || value.front() == '-' || value.front() == '@')) {
            result.push_back('\'');
        }
        for (char const ch : value) {
            result.push_back(ch);
            if (ch == '"') {
                result.push_back('"');
            }
        }
        return "\"" + result + "\"";
    }

    std::string history_row_json(HistoryRow const & row)
    {
        return R"({"service_id": ")" + json_escape(row.service_id) + R"(", "checked_at": ")" +
               json_escape(row.checked_at) + R"(", "success": )" + (row.success ? "true" : "false") +
               R"(, "status": ")" + json_escape(row.status) + R"(", "status_code": )" +
               std::to_string(row.status_code) + ", \"latency_ms\": " + std::to_string(row.latency_ms) +
               R"(, "error_message": ")" + json_escape(row.error_message) + "\"}";
    }

    std::string analytics_optional_int(std::optional<std::int64_t> value)
    {
        return value.has_value() ? std::to_string(*value) : "null";
    }

    std::string analytics_optional_double(std::optional<double> value)
    {
        if (!value.has_value()) {
            return "null";
        }
        return fmt::format("{:.2f}", *value);
    }

    std::string analytics_entry_json(ServiceAnalytics const & entry, bool with_identity)
    {
        std::string out = "{";
        if (with_identity) {
            out += R"("service_id": ")" + json_escape(entry.service_id) + R"(", "name": ")" + json_escape(entry.name) +
                   "\", ";
        }
        out += "\"incidents_open\": " + std::to_string(entry.incidents_open) +
               ", \"incidents_closed\": " + std::to_string(entry.incidents_closed) +
               ", \"downtime_seconds\": " + std::to_string(entry.downtime_seconds) +
               ", \"mttr_seconds\": " + analytics_optional_int(entry.mttr_seconds) +
               ", \"longest_incident_seconds\": " + std::to_string(entry.longest_incident_seconds) +
               ", \"checks\": " + analytics_optional_int(entry.checks) +
               ", \"failures\": " + analytics_optional_int(entry.failures) +
               ", \"uptime_percent\": " + analytics_optional_double(entry.uptime_percent) +
               ", \"avg_latency_ms\": " + analytics_optional_double(entry.avg_latency_ms) + "}";
        return out;
    }

    std::string analytics_json(AnalyticsReport const & report)
    {
        std::string out = R"({"from": ")" + json_escape(report.window.from) + R"(", "to": ")" +
                          json_escape(report.window.to) + R"(", "overall": )" +
                          analytics_entry_json(report.overall, false) + ", \"services\": [";
        for (std::size_t i = 0; i < report.services.size(); ++i) {
            if (i > 0) {
                out += ", ";
            }
            out += analytics_entry_json(report.services.at(i), true);
        }
        out += "]}";
        return out;
    }

    // `rows` are newest first; the polyline is drawn oldest to newest.
    std::string sparkline_svg(std::vector<HistoryRow> const & rows, std::string_view label)
    {
        if (rows.size() < 2) {
            return {};
        }
        double min_value = rows.front().latency_ms;
        double max_value = min_value;
        bool any_failure = false;
        for (auto const & row : rows) {
            min_value   = std::min(min_value, row.latency_ms);
            max_value   = std::max(max_value, row.latency_ms);
            any_failure = any_failure || !row.success;
        }
        constexpr double kWidth  = 320.0;
        constexpr double kHeight = 48.0;
        constexpr double kPad    = 3.0;
        double const span        = max_value - min_value;
        std::string points;
        for (std::size_t i = 0; i < rows.size(); ++i) {
            auto const & row = rows.at(rows.size() - 1 - i);
            double const x =
                kPad + ((kWidth - (2 * kPad)) * static_cast<double>(i) / static_cast<double>(rows.size() - 1));
            double const t = span > 0.0 ? (row.latency_ms - min_value) / span : 0.5;
            double const y = kHeight - kPad - (t * (kHeight - (2 * kPad)));
            points += std::to_string(x) + "," + std::to_string(y) + " ";
        }
        return R"(<svg width="320" height="48" viewBox="0 0 320 48" preserveAspectRatio="none" role="img" )"
               R"(aria-label=")" +
               html_escape(label) + R"("><polyline fill="none" stroke=")" + (any_failure ? "#b42318" : "#067647") +
               R"(" stroke-width="1.5" stroke-linecap="round" stroke-linejoin="round" )"
               R"(vector-effect="non-scaling-stroke" points=")" +
               points + "\"/></svg>";
    }

    // atoi-compatible conversion that checks for conversion errors: returns 0
    // when no digits could be converted or the value is out of int range;
    // otherwise behaves like atoi (leading whitespace/sign skipped, trailing
    // non-digits ignored).
    int safe_atoi(char const * text)
    {
        char* end              = nullptr;
        std::int64_t const val = std::strtol(text, &end, 10);
        if (end == text) {
            return 0;
        }
        if (val > static_cast<std::int64_t>(std::numeric_limits<int>::max()) ||
            val < static_cast<std::int64_t>(std::numeric_limits<int>::min())) {
            return 0;
        }
        return static_cast<int>(val);
    }

    // Platform-specific fsync for a file descriptor
    void sync_fd(int fd)
    {
#ifndef _WIN32
        (void)fdatasync(fd);
#else
        (void)fd;
        // On Windows, _commit is the equivalent but we don't have the fd here
        // The Windows path uses a different write approach
#endif
    }

    // Generates a compact UTC timestamp for backup file naming
    std::string utc_timestamp_compact()
    {
        auto const now    = std::chrono::system_clock::now();
        auto const time_t = std::chrono::system_clock::to_time_t(now);
#ifndef _WIN32
        std::tm tm;
        gmtime_r(&time_t, &tm);
#else
        std::tm tm;
        gmtime_s(&tm, &time_t);
#endif
        std::array<char, 16> buffer{};
        std::strftime(buffer.data(), buffer.size(), "%Y%m%d%H%M%S", &tm);
        return {buffer.data()};
    }

} // namespace

WebServer::WebServer(Storage& storage) : storage_(storage)
{
}

WebServer::~WebServer()
{
    stop();
}

uint16_t WebServer::port() const noexcept
{
    return port_.load(std::memory_order_acquire);
}

void WebServer::record_flap_event(std::string const & service_id, std::string const & kind, std::string const & message)
{
    if (!incidents_.has_value()) {
        return;
    }
    try {
        (void)incidents_->append_event(service_id, kind, message);
    } catch (std::exception const & error) {
        // A timeline failure must never kill the engine loop.
        std::cerr << "pinghq: cannot append incident event: " << error.what() << '\n';
    }
}

void WebServer::start(Config const & config)
{
    if (running_) {
        throw std::runtime_error("webserver already started");
    }

    config_      = config;
    config_path_ = fs::path(config.data_dir) / "config.json";

    // Built once and reused for every reply, including errors and assets.
    extra_headers_ =
        "Referrer-Policy: no-referrer\r\n"
        "Cross-Origin-Resource-Policy: same-origin\r\n";
    if (!config.web.allowed_origin.empty()) {
        extra_headers_ += "Access-Control-Allow-Origin: " + config.web.allowed_origin + "\r\n";
    }

    fs::path const data_dir(config.data_dir);
    std::error_code ec;
    fs::create_directories(data_dir, ec);
    if (ec) {
        throw std::runtime_error("cannot create data directory " + data_dir.string() + ": " + ec.message());
    }
#ifndef _WIN32
    fs::permissions(data_dir, fs::perms::owner_all, fs::perm_options::replace, ec);
    if (ec) {
        // The directory may belong to another user (e.g. a bind-mounted volume),
        // so tightening its mode is best effort; the server must still start.
        std::cerr << "warning: cannot restrict data directory " << data_dir.string() << ": " << ec.message() << '\n';
    }
#endif

    // Persist initial config so it can be loaded later (tests, restarts)
    std::string const initial_json = to_json(config, false);
#ifndef _WIN32
    int const fd = pinghq_open(config_path_.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd >= 0) {
        write(fd, initial_json.data(), initial_json.size());
        sync_fd(fd);
        close(fd);
    }
#else
    std::ofstream out(config_path_, std::ios::binary | std::ios::trunc);
    out << initial_json;
    out.flush();
    out.close();
#endif

    // Ownership order matters: both managers borrow the DB, and the incident
    // manager restores overrides into the long-lived Storage. Tear down any
    // prior incident manager (stopping its periodic thread) before reopening DB.
    if (incidents_) {
        incidents_->stop_periodic_cleanup();
        incidents_.reset();
    }
    auth_.reset();
    db_.emplace(data_dir / "pinghq.db");
    if (!db_->open()) {
        throw std::runtime_error("cannot open database " + (data_dir / "pinghq.db").string());
    }
    // Read-only consumer of the monitor's check history. Absent file/table
    // means "no history", not an error. The monitor may create it later, but
    // in the normal startup order it already exists.
    history_db_.reset();
    std::filesystem::path const history_path = data_dir / "check_history.db";
    std::error_code history_ec;
    if (std::filesystem::exists(history_path, history_ec)) {
        history_db_.emplace(history_path);
        if (!history_db_->open()) {
            history_db_.reset();
        }
    }
    // users/identities are owned by AuthManager (it also migrates the legacy
    // single-admin table); only the session table is created here.
    db_->exec(
        "CREATE TABLE IF NOT EXISTS sessions ("
        "token TEXT PRIMARY KEY,"
        "user_id INTEGER,"
        "csrf_token TEXT NOT NULL,"
        "created_at TEXT NOT NULL,"
        "expires_at TEXT NOT NULL"
        ")");
    bool const first_run = !std::filesystem::exists(AuthManager::first_password_file(data_dir));
    auth_.emplace(*db_);
    auth_->provision_first_admin(data_dir);
    incidents_.emplace(*db_, storage_);
    // Incident mutations fan out to SSE subscribers; the registry queues
    // them so the writing still happens on the poll thread.
    incidents_->set_event_sink([this](std::string_view event, IncidentSnapshot const & incident) {
        sse_registry_.broadcast(event, incident_json(incident));
    });
    incidents_->set_retention(config.incidents); // before ensure_schema starts periodic cleanup
    incidents_->ensure_schema();
    incidents_->reapply_open_incidents();

    if (first_run) {
        // Only the path is printed; never the bootstrap password itself.
        std::cout << AuthManager::first_password_file(data_dir) << '\n';
    }

    stop_.store(false, std::memory_order_release);
    mg_mgr_init(&mgr_);
    if (!mg_wakeup_init(&mgr_)) {
        mg_mgr_free(&mgr_);
        throw std::runtime_error("cannot initialize webserver wakeup pipe");
    }

    // Mongoose's mg_atone() treats an unbracketed host containing ':' as a
    // malformed IPv4 address and falls back to a wildcard bind. Bracket IPv6
    // literals so ::1 stays loopback instead of becoming publicly reachable.
    std::string host = config.web.bind;
    if (host.find(':') != std::string::npos && host.front() != '[' && host.back() != ']') {
        host = "[" + host + "]";
    }
    std::string const address             = host + ":" + std::to_string(config.web.port);
    std::string const url                 = "http://" + address;
    struct mg_connection const * listener = mg_http_listen(&mgr_, url.c_str(), &WebServer::event_handler, this);
    if (listener == nullptr) {
        if (incidents_) {
            incidents_->stop_periodic_cleanup(); // started in ensure_schema
        }
        mg_mgr_free(&mgr_);
        stop_.store(true, std::memory_order_release);
        throw std::runtime_error("cannot start webserver on " + address);
    }

    port_.store(mg_ntohs(listener->loc.port), std::memory_order_release);
    running_ = true;
    try {
        thread_ = std::thread([this] {
            auto last_heartbeat         = std::chrono::steady_clock::now();
            auto last_status_broadcast  = last_heartbeat;
            std::uint64_t last_revision = storage_.revision();
            while (!stop_.load(std::memory_order_acquire)) {
                mg_mgr_poll(&mgr_, 100);
                // SSE writes only happen here, on mongoose's own thread.
                sse_registry_.flush_pending();
                auto const now = std::chrono::steady_clock::now();
                if (now - last_heartbeat >= std::chrono::seconds(30)) {
                    sse_registry_.send_heartbeat();
                    last_heartbeat = now;
                }
                std::uint64_t const revision = storage_.revision();
                // Checks arrive in bursts; coalesce to at most one event per
                // second. last_revision only advances when the event is sent,
                // so a throttled change is not lost.
                if (revision != last_revision && now - last_status_broadcast >= std::chrono::seconds(1)) {
                    last_revision = revision;
                    sse_registry_.broadcast("status.updated", renderer_.render_json(storage_));
                    last_status_broadcast = now;
                }
            }
        });
        // Workers keep blocking provider calls off the poll thread.
        for (int i = 0; i < kOidcWorkerCount; ++i) {
            oidc_workers_.emplace_back([this] {
                oidc_worker_loop();
            });
        }
    } catch (...) {
        stop_.store(true, std::memory_order_release);
        {
            std::scoped_lock const lock(oidc_job_mutex_);
            oidc_job_cv_.notify_all();
        }
        for (auto& worker : oidc_workers_) {
            if (worker.joinable()) {
                worker.join();
            }
        }
        oidc_workers_.clear();
        if (thread_.joinable()) {
            thread_.join();
        }
        mg_mgr_free(&mgr_);
        port_.store(0, std::memory_order_release);
        running_ = false;
        throw;
    }
}

void WebServer::stop()
{
    // Stop retention cleanup before tearing down mongoose/DB; safe if not running.
    if (incidents_) {
        incidents_->stop_periodic_cleanup();
    }
    if (!running_) {
        return;
    }
    stop_.store(true, std::memory_order_release);
    if (thread_.joinable()) {
        thread_.join();
    }
    {
        // Wake idle workers; running jobs finish (their HTTP deadline bounds
        // the wait) before the manager they wake is freed.
        std::scoped_lock const lock(oidc_job_mutex_);
        oidc_job_cv_.notify_all();
    }
    for (auto& worker : oidc_workers_) {
        if (worker.joinable()) {
            worker.join();
        }
    }
    oidc_workers_.clear();
    mg_mgr_free(&mgr_);
    history_db_.reset();
    port_.store(0, std::memory_order_release);
    running_ = false;
}

namespace
{
    // Binds the data-confirm attributes that replaced inline onclick handlers
    // and the mobile navigation toggle.
    constexpr std::string_view kSharedScript =
        "document.addEventListener('click', function (event) {\n"
        "  var button = event.target.closest('button[data-confirm]');\n"
        "  if (button && !window.confirm(button.dataset.confirm)) {\n"
        "    event.preventDefault();\n"
        "    event.stopPropagation();\n"
        "    return;\n"
        "  }\n"
        "  var toggle = event.target.closest('[data-nav-toggle]');\n"
        "  if (!toggle) return;\n"
        "  var sidebar = toggle.closest('.sidebar');\n"
        "  if (!sidebar) return;\n"
        "  var open = sidebar.classList.toggle('nav-open');\n"
        "  toggle.setAttribute('aria-expanded', open ? 'true' : 'false');\n"
        "  toggle.textContent = open ? 'Close' : 'Menu';\n"
        "});\n";

    // Only nonce'd inline style/script elements are allowed: no style
    // attributes, no external scripts, no framing, plugins or form hijacking.
    std::string csp_header(std::string const & nonce)
    {
        return "Content-Security-Policy: default-src 'self'; script-src 'nonce-" + nonce + "'; style-src 'nonce-" +
               nonce + "'; object-src 'none'; base-uri 'self'; form-action 'self'; frame-ancestors 'none'\r\n";
    }

    void insert_before(std::string& html, std::string_view marker, std::string const & snippet)
    {
        auto const pos = html.find(marker);
        if (pos == std::string::npos) {
            html += snippet; // no marker: appended, the browser still applies it
            return;
        }
        html.insert(pos, snippet);
    }

} // namespace

void WebServer::send_reply(
    struct mg_connection* c, int status, std::string const & headers, std::string_view body) const
{
    std::string const all = headers + extra_headers_;
    pinghq_http_reply_raw(c, status, all.c_str(), body.data(), body.size());
}

void WebServer::send_html(
    struct mg_connection* c, int status, std::string html, std::string const & extra_headers) const
{
    std::string const nonce = random_hex(16);
    // StatusRenderer embeds the shared stylesheet itself (so file reports are
    // styled without a header); skip the injection when its marker is present.
    if (html.find(kUiStylesMarker) == std::string::npos) {
        insert_before(html, "</head>", "<style nonce=\"" + nonce + "\">" + std::string(kSharedStyles) + "</style>");
    }
    insert_before(html, "</body>", "<script nonce=\"" + nonce + "\">" + std::string(kSharedScript) + "</script>");
    std::string const placeholder(kCspNoncePlaceholder);
    for (auto pos = html.find(placeholder); pos != std::string::npos;
         pos      = html.find(placeholder, pos + nonce.size())) {
        html.replace(pos, placeholder.size(), nonce);
    }
    send_reply(c, status, std::string(kHtmlHeaders) + csp_header(nonce) + extra_headers, html);
}

// Auth gate for config routes: validates session, checks must_change_password.
// Sets csrf_out to the session CSRF token on success. Returns true on success,
// false on failure (redirect already sent).
bool WebServer::require_admin_config(struct mg_connection* c, struct mg_http_message* hm, std::string& csrf_out)
{
    std::string token;
    int user_id = 0;
    std::string role;
    if (!session_for(hm, csrf_out, token, &user_id, &role)) {
        send_reply(c, 303, redirect_headers("/login"), "See Other");
        return false;
    }
    if (auth_->must_change_password(user_id)) {
        send_reply(c, 303, redirect_headers("/admin/password"), "See Other");
        return false;
    }
    if (!role_allows(role, "admin")) {
        send_reply(c, 403, kTextHeaders, "Administrator role required");
        return false;
    }
    return true;
}

// Atomically writes config to disk: temp file + fsync + backup + atomic rename
bool WebServer::write_config_atomic(Config const & new_config, std::string_view section, bool requires_restart)
{
    std::scoped_lock const lock(config_write_mutex_);

    // 1. Validate (defense in depth) - full config validation via load_config
    // Serialize to JSON first, then validate by parsing
    std::string json = to_json(new_config, false);

    std::cerr << "DEBUG write_config_atomic: json length=" << json.length() << '\n';

    // 2. Temp file in same directory
    std::filesystem::path const config_path = config_path_;
    std::filesystem::path tmp_path          = config_path;
    tmp_path += ".tmp." + random_hex(16);

    std::cerr << "DEBUG write_config_atomic: config_path=" << config_path << " tmp_path=" << tmp_path << '\n';

    // 3. Write temp file using low-level I/O for proper fsync
#ifndef _WIN32
    int const fd = pinghq_open(tmp_path.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0) {
        std::cerr << "DEBUG write_config_atomic: open failed" << '\n';
        return false;
    }
    ssize_t const written = write(fd, json.data(), json.size());
    if (std::cmp_not_equal(written, json.size())) {
        std::cerr << "DEBUG write_config_atomic: write failed, written=" << written << " expected=" << json.size()
                  << '\n';
        close(fd);
        std::error_code ec;
        std::filesystem::remove(tmp_path, ec);
        return false;
    }
    sync_fd(fd);
    close(fd);
#else
    // Windows: use ofstream with flush
    std::ofstream out(tmp_path, std::ios::binary | std::ios::trunc);
    if (!out) {
        return false;
    }
    out << json;
    if (!out) {
        std::error_code ec;
        std::filesystem::remove(tmp_path, ec);
        return false;
    }
    out.flush();
    out.close();
#endif

    std::cerr << "DEBUG write_config_atomic: temp file written, validating..." << '\n';

    // 4. Full validation: parse the temp file to ensure it's valid config
    try {
        Config const validated = load_config(tmp_path);
        (void)validated; // Validation successful, config is well-formed
        std::cerr << "DEBUG write_config_atomic: validation passed" << '\n';
    } catch (ConfigError const & e) {
        std::cerr << "DEBUG write_config_atomic: ConfigError: " << e.what() << '\n';
        std::error_code ec;
        std::filesystem::remove(tmp_path, ec);
        return false;
    } catch (std::exception const & e) {
        std::cerr << "DEBUG write_config_atomic: std::exception: " << e.what() << '\n';
        std::error_code ec;
        std::filesystem::remove(tmp_path, ec);
        return false;
    }

    // 5. Backup current
    std::cerr << "DEBUG write_config_atomic: creating backup..." << '\n';
    if (std::filesystem::exists(config_path)) {
        auto backup = config_path;
        backup += ".bak." + utc_timestamp_compact() + "." + random_hex(8);
        std::error_code ec;
        std::filesystem::copy_file(config_path, backup, ec);
        if (ec) {
            std::cerr << "DEBUG write_config_atomic: backup copy failed: " << ec.message() << '\n';
            std::filesystem::remove(tmp_path, ec);
            return false;
        }
        std::cerr << "DEBUG write_config_atomic: backup created at " << backup << '\n';
        // fsync the backup file
#ifndef _WIN32
        int const bak_fd = pinghq_open(backup.c_str(), O_RDONLY, 0);
        if (bak_fd >= 0) {
            sync_fd(bak_fd);
            close(bak_fd);
        }
#endif
    }

    // 6. Atomic rename
    std::cerr << "DEBUG write_config_atomic: renaming..." << '\n';
    std::error_code ec;
    std::filesystem::rename(tmp_path, config_path, ec);
    if (ec) {
        std::cerr << "DEBUG write_config_atomic: rename failed: " << ec.message() << '\n';
        std::filesystem::remove(tmp_path, ec);
        return false;
    }
    std::cerr << "DEBUG write_config_atomic: rename succeeded" << '\n';

    sse_registry_.broadcast(
        "config.updated",
        R"({"section":")" + json_escape(section) + R"(","requires_restart":)" + (requires_restart ? "true" : "false") +
            "}");
    return true;
}

// Secret fields that should be masked in forms
static constexpr std::array<std::string_view, 4> kSecretFields = {
    "webhook_url", "email.smtp_url", "email.username", "email.password"};

// Check if a field name is a secret field
bool is_secret_field(std::string_view field_name)
{
    return std::ranges::any_of(kSecretFields, [field_name](std::string_view secret) {
        return field_name == secret;
    });
}

// Mask a secret value for display in forms
std::string mask_secret(std::string const & value)
{
    constexpr std::string_view kMask = "•";
    if (value.size() <= 6) {
        std::string result;
        for (size_t i = 0; i < value.size(); ++i) {
            result += kMask;
        }
        return result;
    }
    return value.substr(0, 3) + std::string(value.size() - 6, kMask.at(0)) + value.substr(value.size() - 3);
}

// Shared form rendering for config sections
std::string WebServer::render_config_form(
    std::string_view section,
    FormParams const & values,
    std::string_view error_field,
    std::string_view error_message,
    std::string_view csrf)
{
    std::string title;
    std::string subtitle;
    if (section == "alerts") {
        title    = "Alerts";
        subtitle = "Choose how pinghq notifies you about down, recovery and maintenance events.";
    } else if (section == "web") {
        title    = "Web server";
        subtitle = "Control where the web interface listens and how it behaves behind a proxy.";
    } else if (section == "history") {
        title    = "History retention";
        subtitle = "Decide how long check results are kept and how often old rows are cleaned up.";
    } else if (section == "flap") {
        title    = "Flap detection";
        subtitle = "Catch services that oscillate between up and down instead of settling.";
    } else {
        title    = std::string(section);
        subtitle = "Update this configuration section.";
    }

    std::string active(section);
    if (section == "history") {
        active = "history-settings";
    }
    std::string html = page_start(title, active, csrf);
    html += page_header("Configuration", title, subtitle);
    html += "<div class=\"section-stack\">";
    if (error_field == "restart_banner") {
        html += "<div class=\"alert alert-warning\" role=\"status\"><div><strong>Configuration saved.</strong> " +
                html_escape(error_message) + "</div></div>";
    } else if (!error_field.empty()) {
        html += "<div class=\"alert alert-error\" role=\"alert\"><div><strong>Could not save this setting.</strong> " +
                html_escape(error_message) + "</div></div>";
    }
    html += "<form method=\"post\" action=\"/admin/config/" + html_escape(section) + "\" class=\"panel\">";
    html += "<div class=\"panel-body\">";
    html += "<input type=\"hidden\" name=\"csrf\" value=\"" + html_escape(csrf) + "\">";

    auto checkbox = [](std::string_view id,
                       std::string_view name,
                       bool checked,
                       std::string_view label,
                       std::string_view hint   = {},
                       std::string_view suffix = {}) {
        std::string out = "<label class=\"check-row\" for=\"" + std::string(id) + "\">";
        out += "<input id=\"" + std::string(id) + "\" type=\"checkbox\" name=\"" + std::string(name) + "\"";
        if (checked) {
            out += " checked";
        }
        out += "><span><strong>" + std::string(label);
        if (!suffix.empty()) {
            out += " " + std::string(suffix);
        }
        out += "</strong>";
        if (!hint.empty()) {
            out += "<span class=\"field-hint\">" + std::string(hint) + "</span>";
        }
        out += "</span></label>";
        return out;
    };

    if (section == "alerts") {
        bool const webhook_enabled = form_value(values, "enabled") == "on" || form_value(values, "enabled") == "true";
        bool const email_enabled =
            form_value(values, "email.enabled") == "on" || form_value(values, "email.enabled") == "true";
        std::string const webhook_hint  = form_value(values, "webhook_url").empty() ?
                                              "Leave blank if webhooks are not used." :
                                              "A webhook URL is configured. Leave blank to keep the current value.";
        std::string const smtp_hint     = form_value(values, "email.smtp_url").empty() ?
                                              "Leave blank if SMTP is not configured." :
                                              "An SMTP server is configured. Leave blank to keep the current value.";
        std::string const username_hint = form_value(values, "email.username").empty() ?
                                              "Optional. Set together with an SMTP password." :
                                              "A username is configured. Leave blank to keep the current value.";
        auto const transport_state      = [](bool enabled) {
            return enabled ? std::string(R"( <span class="badge badge-up">Enabled</span>)") :
                             std::string(R"( <span class="badge badge-neutral">Disabled</span>)");
        };

        html += "<fieldset class=\"fieldset" + std::string(webhook_enabled ? "" : " is-inactive") +
                "\"><legend>Webhook" + transport_state(webhook_enabled) + "</legend>";
        html += "<div class=\"form-grid\">";
        html += "<div class=\"field-full\">" +
                checkbox(
                    "alerts-enabled",
                    "enabled",
                    webhook_enabled,
                    "Enable webhook alerts",
                    "Send HTTP notifications when a service changes state.") +
                "</div>";
        html +=
            "<div class=\"field field-full\"><label for=\"webhook-url\">Webhook URL</label>"
            "<input id=\"webhook-url\" type=\"text\" name=\"webhook_url\" value=\"\" "
            "placeholder=\"https://hooks.example.com/alert\" autocomplete=\"off\">"
            "<p class=\"field-hint\">" +
            webhook_hint + "</p></div>";
        html +=
            "<div class=\"field-full check-stack\">" +
            checkbox("alerts-on-down", "on_down", form_value(values, "on_down") == "on", "Notify on down") +
            checkbox(
                "alerts-on-recovery", "on_recovery", form_value(values, "on_recovery") == "on", "Notify on recovery") +
            checkbox(
                "alerts-on-maintenance",
                "on_maintenance",
                form_value(values, "on_maintenance") == "on",
                "Notify on maintenance") +
            "</div>";
        html +=
            "<div class=\"field\"><label for=\"alerts-timeout\">Request timeout (seconds)</label>"
            "<input id=\"alerts-timeout\" type=\"number\" name=\"timeout_seconds\" min=\"1\" max=\"300\" value=\"" +
            html_escape(form_value(values, "timeout_seconds")) + "\" required></div>";
        html +=
            "<div class=\"field\"><label for=\"alerts-retries\">Max retries</label>"
            "<input id=\"alerts-retries\" type=\"number\" name=\"max_retries\" min=\"0\" max=\"5\" value=\"" +
            html_escape(form_value(values, "max_retries")) + "\" required></div>";
        html += "</div></fieldset>";

        html += "<fieldset class=\"fieldset" + std::string(email_enabled ? "" : " is-inactive") + "\"><legend>Email" +
                transport_state(email_enabled) + "</legend><div class=\"form-grid\">";
        html += "<div class=\"field-full\">" +
                checkbox(
                    "email-enabled",
                    "email.enabled",
                    email_enabled,
                    "Enable email alerts",
                    "Deliver notifications through your SMTP server.") +
                "</div>";
        html += "<div class=\"field-full\">" +
                checkbox(
                    "email-starttls",
                    "email.starttls",
                    form_value(values, "email.starttls") == "on",
                    "Use STARTTLS",
                    "Upgrade the SMTP connection to an encrypted channel.") +
                "</div>";
        html +=
            "<div class=\"field field-full\"><label for=\"email-smtp-url\">SMTP URL</label>"
            "<input id=\"email-smtp-url\" type=\"text\" name=\"email.smtp_url\" value=\"\" "
            "placeholder=\"smtp://smtp.example.com:587\" autocomplete=\"off\">"
            "<p class=\"field-hint\">" +
            smtp_hint + "</p></div>";
        html +=
            "<div class=\"field\"><label for=\"email-from\">From address</label>"
            "<input id=\"email-from\" type=\"email\" name=\"email.from\" value=\"" +
            html_escape(form_value(values, "email.from")) + "\" placeholder=\"alerts@example.com\"></div>";
        html +=
            "<div class=\"field\"><label for=\"email-to\">Recipient address</label>"
            "<input id=\"email-to\" type=\"email\" name=\"email.to\" value=\"" +
            html_escape(form_value(values, "email.to")) + "\" placeholder=\"ops@example.com\"></div>";
        html +=
            "<div class=\"field\"><label for=\"email-username\">SMTP username</label>"
            "<input id=\"email-username\" type=\"text\" name=\"email.username\" value=\"\" "
            "placeholder=\"alerts@example.com\" autocomplete=\"off\">"
            "<p class=\"field-hint\">" +
            username_hint + "</p></div>";
        html +=
            "<div class=\"field\"><label for=\"email-password\">SMTP password</label>"
            "<input id=\"email-password\" type=\"password\" name=\"email.password\" value=\"\" "
            "placeholder=\"••••••\" autocomplete=\"new-password\">"
            "<p class=\"field-hint\">Leave blank to keep the current password.</p></div>";
        html += "</div></fieldset>";
    } else if (section == "web") {
        bool const web_enabled = form_value(values, "enabled") == "on" || form_value(values, "enabled") == "true";
        bool const secure_cookies =
            form_value(values, "secure_cookies") == "on" || form_value(values, "secure_cookies") == "true";
        constexpr std::string_view restart = R"(<span class="badge badge-warning">Restart required</span>)";

        html += "<fieldset class=\"fieldset\"><legend>Listener</legend><div class=\"form-grid\">";
        html += "<div class=\"field-full\">" +
                checkbox(
                    "web-enabled",
                    "enabled",
                    web_enabled,
                    "Enable web server",
                    "Serve the status page and admin interface.",
                    restart) +
                "</div>";
        html += "<div class=\"field\"><label for=\"web-bind\">Bind address " + std::string(restart) +
                "</label>"
                "<input id=\"web-bind\" type=\"text\" name=\"bind\" value=\"" +
                html_escape(form_value(values, "bind")) + "\" required></div>";
        html += "<div class=\"field\"><label for=\"web-port\">Port " + std::string(restart) +
                "</label>"
                "<input id=\"web-port\" type=\"number\" name=\"port\" min=\"1\" max=\"65535\" value=\"" +
                html_escape(form_value(values, "port")) + "\" required></div>";
        html +=
            "<div class=\"field field-full\"><label for=\"web-static-dir\">Static asset directory</label>"
            "<input id=\"web-static-dir\" type=\"text\" name=\"static_dir\" value=\"" +
            html_escape(form_value(values, "static_dir")) +
            "\" placeholder=\"Optional\">"
            "<p class=\"field-hint\">Directory served under <code>/assets/</code>.</p></div>";
        html += "</div></fieldset>";

        html += "<fieldset class=\"fieldset\"><legend>Display and access</legend><div class=\"form-grid\">";
        html +=
            "<div class=\"field\"><label for=\"web-refresh\">Status refresh interval (seconds)</label>"
            "<input id=\"web-refresh\" type=\"number\" name=\"refresh_seconds\" min=\"0\" value=\"" +
            html_escape(form_value(values, "refresh_seconds")) +
            "\" required>"
            "<p class=\"field-hint\">0 disables automatic refresh on the public status page.</p></div>";
        html +=
            "<div class=\"field\"><label for=\"web-origin\">Allowed origin (CORS)</label>"
            "<input id=\"web-origin\" type=\"text\" name=\"allowed_origin\" value=\"" +
            html_escape(form_value(values, "allowed_origin")) +
            "\" placeholder=\"https://status.example.com\">"
            "<p class=\"field-hint\">Leave blank to keep API access same-origin.</p></div>";
        html += "<div class=\"field-full\">" +
                checkbox(
                    "web-secure-cookies",
                    "secure_cookies",
                    secure_cookies,
                    "Secure cookies (HTTPS only)",
                    "Mark session cookies as Secure and use the host-only prefix.",
                    restart) +
                "</div>";
        html += "</div></fieldset>";
    } else if (section == "history") {
        html += "<fieldset class=\"fieldset\"><legend>Retention policy</legend><div class=\"form-grid\">";
        html +=
            "<div class=\"field\"><label for=\"history-retention\">Retention period (days)</label>"
            "<input id=\"history-retention\" type=\"number\" name=\"check_history_retention_days\" min=\"0\" "
            "max=\"36500\" value=\"" +
            html_escape(form_value(values, "check_history_retention_days")) +
            "\" required>"
            "<p class=\"field-hint\">0 disables age-based cleanup.</p></div>";
        html +=
            "<div class=\"field\"><label for=\"history-max\">Max results per service</label>"
            "<input id=\"history-max\" type=\"number\" name=\"max_check_results\" min=\"0\" max=\"100000000\" "
            "value=\"" +
            html_escape(form_value(values, "max_check_results")) +
            "\" required>"
            "<p class=\"field-hint\">0 disables count-based cleanup.</p></div>";
        html +=
            "<div class=\"field\"><label for=\"history-cleanup\">Cleanup interval (seconds)</label>"
            "<input id=\"history-cleanup\" type=\"number\" name=\"cleanup_interval_seconds\" min=\"1\" "
            "max=\"86400\" value=\"" +
            html_escape(form_value(values, "cleanup_interval_seconds")) + "\" required></div>";
        html += "</div></fieldset>";
    } else if (section == "flap") {
        bool const flap_enabled = form_value(values, "enabled") == "on" || form_value(values, "enabled") == "true";
        html += "<fieldset class=\"fieldset\"><legend>Flap detection</legend><div class=\"form-grid\">";
        html += "<div class=\"field-full\">" +
                checkbox(
                    "flap-enabled",
                    "enabled",
                    flap_enabled,
                    "Enable flap detection",
                    "Flag a service after too many state changes in a short window.") +
                "</div>";
        html +=
            "<div class=\"field\"><label for=\"flap-window\">Window (seconds)</label>"
            "<input id=\"flap-window\" type=\"number\" name=\"window_seconds\" min=\"1\" max=\"86400\" value=\"" +
            html_escape(form_value(values, "window_seconds")) + "\" required></div>";
        html +=
            "<div class=\"field\"><label for=\"flap-threshold\">Start threshold</label>"
            "<input id=\"flap-threshold\" type=\"number\" name=\"start_threshold\" min=\"2\" max=\"16\" value=\"" +
            html_escape(form_value(values, "start_threshold")) +
            "\" required>"
            "<p class=\"field-hint\">Number of state changes that triggers a flap.</p></div>";
        html +=
            "<div class=\"field\"><label for=\"flap-stability\">Stability (seconds)</label>"
            "<input id=\"flap-stability\" type=\"number\" name=\"stability_seconds\" min=\"1\" max=\"86400\" "
            "value=\"" +
            html_escape(form_value(values, "stability_seconds")) +
            "\" required>"
            "<p class=\"field-hint\">Time to wait before a service is considered stable again.</p></div>";
        html += "</div></fieldset>";
    } else {
        html += "<p class=\"muted\">This configuration section is not available.</p>";
    }

    html +=
        "<div class=\"form-actions\">"
        "<button type=\"submit\" class=\"button button-primary\">Save changes</button>"
        "<a class=\"button button-ghost\" href=\"/admin/config\">Cancel</a></div>";
    html += "</div></form></div>";
    html += page_end();
    return html;
}

std::string WebServer::render_services_list(std::string_view csrf)
{
    auto get_type_name = [](CheckType type) -> std::string {
        switch (type) {
        case CheckType::Http:
            return "http";
        case CheckType::Tcp:
            return "tcp";
        case CheckType::Icmp:
            return "icmp";
        case CheckType::Custom:
            return "custom";
        }
        return "http";
    };

    std::string html = page_start("Services", "services", csrf);
    html += page_header(
        "Configuration",
        "Services",
        "Configure the endpoints and checks pinghq monitors.",
        R"(<a class="button button-primary" href="/admin/config/services/new">Add service</a>)");
    if (config_.services.empty()) {
        html +=
            "<div class=\"panel empty-state\"><h3>No services yet</h3>"
            "<p>Add your first endpoint or host to start monitoring.</p>"
            "<a class=\"button button-primary\" href=\"/admin/config/services/new\">Add service</a></div>";
    } else {
        html +=
            "<section class=\"panel\"><div class=\"panel-header\"><h2 class=\"panel-title\">All services</h2>"
            "<span class=\"panel-subtitle\">" +
            std::to_string(config_.services.size()) +
            " configured</span></div>"
            "<div class=\"table-wrap\"><table><thead><tr><th>Service</th><th>ID</th>"
            "<th>Type</th><th>Target</th><th>Interval</th><th class=\"text-right\">Actions"
            "</th></tr></thead><tbody>";
        for (auto const & svc : config_.services) {
            html += "<tr><td><strong>" + html_escape(svc->name) + "</strong></td>";
            html += "<td class=\"mono\">" + html_escape(svc->id) + "</td>";
            html += "<td><span class=\"tag tag-type\">" + html_escape(get_type_name(svc->type)) + "</span></td>";
            html += "<td class=\"mono\">" + html_escape(svc->target) + "</td>";
            html += "<td class=\"nowrap\">" + std::to_string(svc->interval) + " s</td>";
            html += "<td><div class=\"action-row\"><a class=\"button button-sm\" href=\"/admin/config/services/" +
                    html_escape(svc->id) + "/edit\">Edit</a>";
            html += "<form method=\"post\" action=\"/admin/config/services/" + html_escape(svc->id) +
                    "/delete\" class=\"inline-form\">"
                    "<input type=\"hidden\" name=\"csrf\" value=\"" +
                    html_escape(csrf) + "\">" +
                    R"(<button type="submit" class="button button-sm button-danger" data-confirm="Delete service )" +
                    html_escape(svc->id) + R"(">Delete</button></form></div></td></tr>)";
        }
        html += "</tbody></table></div></section>";
    }
    html += page_end();
    return html;
}

std::string WebServer::render_identities_page(std::string_view csrf, std::string_view error)
{
    std::string html = page_start("Admin identities", "identities", csrf);
    html += page_header(
        "Access",
        "Admin identities",
        "Only these identities may administer pinghq. OIDC identities are keyed by oidc|<issuer>|<subject>; "
        "nothing is provisioned automatically.");
    html += "<div class=\"section-stack\">";
    if (!error.empty()) {
        html += "<div class=\"alert alert-error\" role=\"alert\">" + html_escape(error) + "</div>";
    }
    html +=
        "<section class=\"panel\"><div class=\"panel-header\"><h2 class=\"panel-title\">Allowed identities</h2>"
        "</div><div class=\"table-wrap\"><table><thead><tr><th>User</th><th>Identity</th><th>Type</th>"
        "<th>Created</th><th class=\"text-right\">Actions</th></tr></thead><tbody>";
    for (auto const & identity : auth_->list_identities()) {
        auto const owner       = auth_->user(identity.user_id);
        std::string owner_name = "(deleted)";
        if (owner.has_value()) {
            owner_name = owner->username;
        }
        html += "<tr><td><strong>" + html_escape(owner_name) + "</strong></td>";
        html += "<td class=\"mono\">" + html_escape(identity.identity_key) + "</td>";
        html += "<td><span class=\"tag tag-type\">" + html_escape(identity.type) + "</span></td>";
        html += "<td class=\"mono\">" + html_escape(identity.created_at) + "</td>";
        html += "<td class=\"text-right\">";
        if (identity.type == "local") {
            html += R"(<span class="badge badge-neutral">break-glass account</span>)";
        } else {
            html += R"(<form method="post" action="/admin/identities/delete" class="inline-form">)"
                    R"(<input type="hidden" name="csrf" value=")" +
                    html_escape(csrf) + R"("><input type="hidden" name="id" value=")" + std::to_string(identity.id) +
                    R"("><button type="submit" class="button button-sm button-danger" )"
                    R"(data-confirm="Remove this identity?">Remove</button></form>)";
        }
        html += "</td></tr>";
    }
    html += "</tbody></table></div></section>";
    html +=
        "<section class=\"panel\"><div class=\"panel-header\"><h2 class=\"panel-title\">Add identity</h2></div>"
        "<div class=\"panel-body\"><form method=\"post\" action=\"/admin/identities\">"
        "<input type=\"hidden\" name=\"csrf\" value=\"" +
        html_escape(csrf) + "\"><div class=\"form-grid\">";
    html +=
        "<div class=\"field\"><label for=\"identity-user\">User</label><select id=\"identity-user\" "
        "name=\"user_id\">";
    for (auto const & user : auth_->list_users()) {
        html += "<option value=\"" + std::to_string(user.id) + "\">" + html_escape(user.username) + " (" +
                html_escape(user.role) + ")</option>";
    }
    html += "</select></div>";
    html +=
        "<div class=\"field\"><label for=\"identity-type\">Type</label><select id=\"identity-type\" name=\"type\">"
        "<option value=\"oidc\">OIDC</option><option value=\"github\">GitHub</option></select></div>";
    html +=
        "<div class=\"field field-full\"><label for=\"identity-key\">Identity key</label>"
        "<input id=\"identity-key\" type=\"text\" name=\"identity_key\" "
        "placeholder=\"oidc|https://accounts.google.com|1234567890\" required></div>";
    html +=
        "</div><div class=\"form-actions\"><button type=\"submit\" class=\"button button-primary\">"
        "Add identity</button></div></form></div></section></div>";
    html += page_end();
    return html;
}

std::string WebServer::render_users_page(std::string_view csrf, std::string_view error, std::string_view notice)
{
    std::string html = page_start("Users & roles", "users", csrf);
    html += page_header("Access", "Users & roles", "Manage who can view, operate and administer this pinghq instance.");
    html += "<div class=\"section-stack\">";
    if (!error.empty()) {
        html += "<div class=\"alert alert-error\" role=\"alert\">" + html_escape(error) + "</div>";
    }
    if (!notice.empty()) {
        html += "<div class=\"alert alert-success\" role=\"status\">" + html_escape(notice) + "</div>";
    }
    html +=
        "<section class=\"panel\"><div class=\"panel-header\"><h2 class=\"panel-title\">Accounts</h2></div>"
        "<div class=\"table-wrap\"><table><thead><tr><th>Username</th><th>Role</th><th>Password</th>"
        "<th>Created</th><th class=\"text-right\">Actions</th></tr></thead><tbody>";
    for (auto const & user : auth_->list_users()) {
        html += "<tr><td><strong>" + html_escape(user.username) +
                "</strong>"
                "<div class=\"panel-subtitle\">ID " +
                std::to_string(user.id) + "</div></td>";
        html +=
            "<td><form method=\"post\" action=\"/admin/users/role\" class=\"inline-form\">"
            R"(<input type="hidden" name="csrf" value=")" +
            html_escape(csrf) + R"("><input type="hidden" name="id" value=")" + std::to_string(user.id) +
            R"("><select name="role" aria-label="Role for )" + html_escape(user.username) + R"(">)";
        for (auto const& [value, label] : std::vector<std::pair<std::string, std::string>>{
                 {"viewer", "Viewer"}, {"operator", "Operator"}, {"admin", "Admin"}}) {
            html += std::string("<option value=\"") + value + "\"" + (user.role == value ? " selected" : "") + ">" +
                    label + "</option>";
        }
        html += R"(</select><button type="submit" class="button button-sm">Set role</button></form></td>)";
        html += "<td>" +
                std::string(
                    user.must_change_password ? R"(<span class="badge badge-warning">Must change</span>)" :
                                                R"(<span class="badge badge-neutral">Set</span>)") +
                "</td>";
        html += "<td class=\"mono\">" + html_escape(user.created_at) + "</td>";
        html += "<td class=\"text-right\"><div class=\"action-row action-row-end\">";
        html += R"(<form method="post" action="/admin/users/password" class="inline-form">)"
                R"(<input type="hidden" name="csrf" value=")" +
                html_escape(csrf) + R"("><input type="hidden" name="id" value=")" + std::to_string(user.id) +
                R"("><button type="submit" class="button button-sm">Reset password</button></form>)";
        html += R"(<span class="action-divider" aria-hidden="true"></span>)";
        html += R"(<form method="post" action="/admin/users/delete" class="inline-form">)"
                R"(<input type="hidden" name="csrf" value=")" +
                html_escape(csrf) + R"("><input type="hidden" name="id" value=")" + std::to_string(user.id) +
                R"("><button type="submit" class="button button-sm button-danger" data-confirm="Delete user )" +
                html_escape(user.username) + R"(">Delete</button></form>)";
        html += "</div></td></tr>";
    }
    html += "</tbody></table></div></section>";
    html +=
        "<section class=\"panel\"><div class=\"panel-header\"><h2 class=\"panel-title\">Add user</h2></div>"
        "<div class=\"panel-body\"><form method=\"post\" action=\"/admin/users\">"
        "<input type=\"hidden\" name=\"csrf\" value=\"" +
        html_escape(csrf) + "\"><div class=\"form-grid\">";
    html +=
        "<div class=\"field\"><label for=\"new-username\">Username</label>"
        "<input id=\"new-username\" type=\"text\" name=\"username\" autocomplete=\"off\" required></div>";
    html +=
        "<div class=\"field\"><label for=\"new-user-password\">Password</label>"
        "<input id=\"new-user-password\" type=\"password\" name=\"password\" autocomplete=\"new-password\" "
        "required></div>";
    html +=
        "<div class=\"field\"><label for=\"new-user-role\">Role</label><select id=\"new-user-role\" name=\"role\">"
        "<option value=\"viewer\">Viewer</option><option value=\"operator\">Operator</option>"
        "<option value=\"admin\">Admin</option></select></div>";
    html +=
        "</div><div class=\"form-actions\"><button type=\"submit\" class=\"button button-primary\">Add user"
        "</button></div></form></div></section></div>";
    html += page_end();
    return html;
}

bool WebServer::history_available()
{
    if (!history_db_ || !history_db_->open()) {
        return false;
    }
    try {
        return !history_db_->query("SELECT name FROM sqlite_master WHERE type='table' AND name='check_results'", {})
                    .empty();
    } catch (std::exception const &) {
        return false;
    }
}

std::vector<HistoryRow> WebServer::history_rows(HistoryQuery const & filter)
{
    if (!history_available()) {
        return {};
    }
    try {
        return query_history(*history_db_, filter);
    } catch (std::exception const &) {
        return {}; // history is best-effort; the dashboard keeps working
    }
}

std::string WebServer::render_history_page(std::string_view csrf)
{
    std::string html = page_start("Check history", "history", csrf);
    html += page_header(
        "Monitor",
        "Check history",
        "Latency trends and the most recent check results.",
        R"(<a class="button button-ghost" href="/admin/analytics">View analytics</a>)");
    if (!history_available()) {
        html +=
            "<div class=\"panel empty-state\"><h3>No check history found</h3>"
            "<p>Check results will appear here once the monitor has stored a few runs.</p></div>";
        html += page_end();
        return html;
    }
    html += "<div class=\"section-stack\">";
    html +=
        "<section class=\"panel\"><div class=\"panel-header\"><h2 class=\"panel-title\">Latency trends</h2>"
        "<span class=\"panel-subtitle\">Last 60 checks per service</span></div>"
        "<div class=\"panel-body\"><div class=\"trend-grid\">";
    for (auto const & service : config_.services) {
        HistoryQuery filter;
        filter.service_id       = service->id;
        filter.limit            = 60;
        std::string const trend = sparkline_svg(history_rows(filter), service->id);
        html += "<div class=\"trend-item\"><div class=\"trend-head\"><span class=\"trend-name\">" +
                html_escape(service->name.empty() ? service->id : service->name) + "</span></div>";
        if (trend.empty()) {
            html += "<div class=\"trend-empty\">Not enough checks yet.</div>";
        } else {
            html += "<div class=\"sparkline-cell\">" + trend + "</div>";
        }
        html += "</div>";
    }
    html += "</div></div></section>";
    html +=
        "<section class=\"panel\"><div class=\"panel-header\"><h2 class=\"panel-title\">Recent checks</h2>"
        "<span class=\"panel-subtitle\">Newest first &middot; latest 100</span></div>"
        "<div class=\"table-wrap table-scroll\"><table "
        "class=\"table-cards\"><thead><tr><th>Time</th><th>Service</th><th>Status</th>"
        "<th>Latency</th><th>Error</th></tr></thead><tbody>";
    HistoryQuery recent;
    recent.limit = 100;
    for (auto const & row : history_rows(recent)) {
        html += "<tr><td class=\"mono nowrap\" data-label=\"Time\">" + html_escape(row.checked_at) +
                "</td><td class=\"mono\" data-label=\"Service\">" + html_escape(row.service_id) +
                "</td><td data-label=\"Status\">";
        if (row.success) {
            html += R"(<span class="badge badge-up"><span class="badge-dot"></span>up</span>)";
        } else {
            html += R"(<span class="badge badge-down"><span class="badge-dot"></span>)" + html_escape(row.status) +
                    "</span>";
        }
        html += "</td><td class=\"nowrap\" data-label=\"Latency\">" + fmt::format("{:.2f} ms", row.latency_ms) +
                "</td><td data-label=\"Error\">" + html_escape(row.error_message) + "</td></tr>";
    }
    html += "</tbody></table></div></section></div>";
    html += page_end();
    return html;
}

std::vector<std::pair<std::string, std::string>> WebServer::service_pairs() const
{
    std::vector<std::pair<std::string, std::string>> pairs;
    pairs.reserve(config_.services.size());
    std::ranges::transform(config_.services, std::back_inserter(pairs), [](std::shared_ptr<Service> const & service) {
        return std::pair<std::string, std::string>{service->id, service->name};
    });
    return pairs;
}

std::string WebServer::render_analytics_page(AnalyticsReport const & report, std::string_view csrf)
{
    auto const percent = [](std::optional<double> value) {
        if (!value.has_value()) {
            return std::string("&mdash;");
        }
        return fmt::format("{:.2f}%", *value);
    };
    auto const latency = [](std::optional<double> value) {
        if (!value.has_value()) {
            return std::string("&mdash;");
        }
        return fmt::format("{:.2f} ms", *value);
    };
    auto const count = [](std::optional<std::int64_t> value) {
        return value.has_value() ? std::to_string(*value) : std::string("&mdash;");
    };
    auto const duration = [](std::optional<std::int64_t> value) {
        if (!value.has_value()) {
            return std::string("&mdash;");
        }
        std::int64_t const seconds = *value;
        if (seconds >= 3600) {
            return std::to_string(seconds / 3600) + " h " + std::to_string((seconds % 3600) / 60) + " min";
        }
        if (seconds >= 60) {
            return std::to_string(seconds / 60) + " min " + std::to_string(seconds % 60) + " s";
        }
        return std::to_string(seconds) + " s";
    };

    std::string html = page_start("Analytics", "analytics", csrf);
    html += page_header(
        "Monitor",
        "Analytics",
        "Incident and check metrics from " + report.window.from + " to " + report.window.to + " (inclusive).");
    auto stat = [&html](std::string_view label, std::string const & value, std::string_view meta = {}) {
        html += "<div class=\"stat-card\"><span class=\"stat-label\">" + html_escape(label) +
                "</span><span class=\"stat-value\">" + value + "</span>";
        if (!meta.empty()) {
            html += "<span class=\"stat-meta\">" + html_escape(meta) + "</span>";
        }
        html += "</div>";
    };
    auto const & overall = report.overall;
    html += "<div class=\"section-stack\">";
    html += "<div class=\"stat-grid\">";
    stat("Uptime", percent(overall.uptime_percent));
    stat("Checks", count(overall.checks));
    stat("Failures", count(overall.failures));
    stat("Avg latency", latency(overall.avg_latency_ms));
    stat("Incidents open", std::to_string(overall.incidents_open));
    stat("Incidents closed", std::to_string(overall.incidents_closed));
    stat("Downtime", duration(overall.downtime_seconds));
    stat("MTTR", duration(overall.mttr_seconds));
    stat("Longest incident", duration(overall.longest_incident_seconds));
    html += "</div>";
    std::string const service_count =
        report.services.size() == 1 ? std::string("1 service") : std::to_string(report.services.size()) + " services";
    html +=
        "<section class=\"panel\"><div class=\"panel-header\"><h2 class=\"panel-title\">Per service</h2>"
        "<span class=\"panel-subtitle\">" +
        service_count +
        "</span></div>"
        "<div class=\"table-wrap\"><table><thead><tr><th>Service</th><th>Uptime</th>"
        "<th>Checks</th><th>Failures</th><th>Avg latency</th><th>Open</th>"
        "<th>Closed</th><th>Downtime</th><th>MTTR</th><th>Longest incident</th></tr></thead><tbody>";
    for (auto const & service : report.services) {
        html += "<tr><td><strong>" + html_escape(service.name.empty() ? service.service_id : service.name) +
                "</strong></td>";
        html += "<td>" + percent(service.uptime_percent) + "</td><td>" + count(service.checks) + "</td><td>" +
                count(service.failures) + "</td><td>" + latency(service.avg_latency_ms) + "</td><td>" +
                std::to_string(service.incidents_open) + "</td><td>" + std::to_string(service.incidents_closed) +
                "</td><td>" + duration(service.downtime_seconds) + "</td><td>" + duration(service.mttr_seconds) +
                "</td><td>" + duration(service.longest_incident_seconds) + "</td></tr>";
    }
    html += "</tbody></table></div></section>";
    if (!history_available()) {
        html +=
            "<div class=\"alert alert-info\">No check history is available, so uptime and latency are omitted."
            "</div>";
    }
    html += "</div>";
    html += page_end();
    return html;
}

std::string WebServer::render_service_form(
    FormParams const & values,
    std::string_view error_field,
    std::string_view error_message,
    std::string_view csrf,
    bool is_edit,
    std::string_view service_id)
{
    std::string const title = is_edit ? "Edit service" : "Add service";
    std::string const subtitle =
        is_edit ? "Update how pinghq checks this service." : "Describe the endpoint or host you want to monitor.";
    std::string html = page_start(title, "services", csrf);
    html += page_header("Configuration", title, subtitle);
    html += "<div class=\"section-stack\">";
    if (!error_field.empty()) {
        html += "<div class=\"alert alert-error\" role=\"alert\"><div><strong>Could not save this service.</strong> " +
                html_escape(error_message) + "</div></div>";
    }
    std::string const action =
        is_edit ? "/admin/config/services/" + std::string(service_id) + "/edit" : "/admin/config/services/new";
    html += "<form method=\"post\" action=\"" + action + "\" class=\"panel\"><div class=\"panel-body\">";
    html += "<input type=\"hidden\" name=\"csrf\" value=\"" + html_escape(csrf) + "\">";
    html += "<div class=\"form-grid\">";
    html +=
        "<div class=\"field\"><label for=\"service-id\">ID</label>"
        "<input id=\"service-id\" type=\"text\" name=\"id\" value=\"" +
        html_escape(is_edit ? service_id : form_value(values, "id")) + "\"" + (is_edit ? " readonly" : " required") +
        ">";
    if (is_edit) {
        html += "<p class=\"field-hint\">The service ID cannot be changed.</p>";
    }
    html += "</div>";
    html +=
        "<div class=\"field\"><label for=\"service-name\">Name</label>"
        "<input id=\"service-name\" type=\"text\" name=\"name\" value=\"" +
        html_escape(form_value(values, "name")) + "\" required></div>";
    html +=
        "<div class=\"field\"><label for=\"service-type\">Check type</label>"
        "<select id=\"service-type\" name=\"type\" required>";
    std::string const type_val = form_value(values, "type");
    for (auto const& [val, label] : std::vector<std::pair<std::string, std::string>>{
             {"http", "HTTP"}, {"tcp", "TCP"}, {"icmp", "ICMP"}, {"custom", "Custom"}}) {
        html += "<option value=\"" + val + "\"" + (type_val == val ? " selected" : "") + ">" + label + "</option>";
    }
    html += "</select></div>";
    html +=
        "<div class=\"field\"><label for=\"service-target\">Target</label>"
        "<input id=\"service-target\" type=\"text\" name=\"target\" value=\"" +
        html_escape(form_value(values, "target")) + "\" placeholder=\"https://example.com/health\" required></div>";
    html +=
        "<div class=\"field\"><label for=\"service-interval\">Interval (seconds)</label>"
        "<input id=\"service-interval\" type=\"number\" name=\"interval_seconds\" min=\"1\" value=\"" +
        html_escape(form_value(values, "interval_seconds")) + "\" required></div>";
    html +=
        "<div class=\"field\"><label for=\"service-timeout\">Timeout (seconds)</label>"
        "<input id=\"service-timeout\" type=\"number\" name=\"timeout_seconds\" min=\"1\" value=\"" +
        html_escape(form_value(values, "timeout_seconds")) + "\" required></div>";
    bool const maintenance = form_value(values, "maintenance") == "on" || form_value(values, "maintenance") == "true";
    html +=
        "<div class=\"field field-full\"><label class=\"check-row\" for=\"service-maintenance\">"
        "<input id=\"service-maintenance\" type=\"checkbox\" name=\"maintenance\" value=\"on\"" +
        std::string(maintenance ? " checked" : "") +
        "><span><strong>Maintenance mode</strong><span class=\"field-hint\">Pause incident alerts while this "
        "service is being worked on.</span></span></label></div>";
    html +=
        "</div><div class=\"form-actions\">"
        "<button type=\"submit\" class=\"button button-primary\">Save changes</button>"
        "<a class=\"button button-ghost\" href=\"/admin/config/services\">Cancel</a></div>";
    html += "</div></form></div>";
    html += page_end();
    return html;
}

std::string WebServer::render_config_dashboard(std::string_view csrf)
{
    std::string html = page_start("Overview", "overview", csrf);
    html += page_header("Admin", "Overview", "Monitor health and manage services, alerts and access from one place.");
    html += "<div class=\"section-stack\">";
    html += "<div class=\"stat-grid\">";
    html += "<div class=\"stat-card\"><span class=\"stat-label\">Services</span><span class=\"stat-value\">" +
            std::to_string(config_.services.size()) + "</span><span class=\"stat-meta\">configured checks</span></div>";
    html += "<div class=\"stat-card\"><span class=\"stat-label\">Web server</span><span class=\"stat-value\">" +
            std::string(config_.web.enabled ? "Enabled" : "Disabled") + "</span><span class=\"stat-meta\">" +
            html_escape(config_.web.bind) + ":" + std::to_string(config_.web.port) + "</span></div>";
    html += "<div class=\"stat-card\"><span class=\"stat-label\">Alerts</span><span class=\"stat-value\">" +
            std::string(config_.alerts.enabled ? "Enabled" : "Disabled") +
            "</span><span class=\"stat-meta\">webhook and email</span></div>";
    html += "<div class=\"stat-card\"><span class=\"stat-label\">Flap detection</span><span class=\"stat-value\">" +
            std::string(config_.flap.enabled ? "Enabled" : "Disabled") +
            "</span><span class=\"stat-meta\">state oscillation guard</span></div>";
    html += "</div>";
    html +=
        "<section class=\"panel\"><div class=\"panel-header\"><h2 class=\"panel-title\">Manage</h2>"
        "<span class=\"panel-subtitle\">Jump to a configuration area</span></div>"
        "<div class=\"panel-body\"><div class=\"nav-card-grid\">";
    auto card = [&html](std::string_view href, std::string_view title, std::string_view desc) {
        html += "<a class=\"nav-card\" href=\"" + html_escape(href) + "\"><span class=\"nav-card-title\">" +
                html_escape(title) +
                "<span class=\"nav-card-arrow\">&rarr;</span></span><span class=\"nav-card-desc\">" +
                html_escape(desc) + "</span></a>";
    };
    card("/admin/config/services", "Services", "Add, edit and remove monitored endpoints and hosts.");
    card("/admin/history", "Check history", "Inspect latency trends and recent check results.");
    card("/admin/analytics", "Analytics", "Review uptime, incidents and response metrics.");
    card("/admin/config/web", "Web server", "Configure binding, refresh and allowed origin.");
    card("/admin/config/alerts", "Alerts", "Set up webhook and email notifications.");
    card("/admin/config/flap", "Flap detection", "Tune thresholds for unstable services.");
    card("/admin/config/history", "History retention", "Control how long check results are kept.");
    card("/admin/users", "Users & roles", "Manage accounts and access levels.");
    card("/admin/identities", "Admin identities", "Allow OIDC or GitHub administrator logins.");
    html += "</div></div></section></div>";
    html += page_end();
    return html;
}

void WebServer::event_handler(struct mg_connection* c, int ev, void* ev_data)
{
    if (ev == MG_EV_WAKEUP && c->fn_data != nullptr) {
        // An OIDC worker finished; the payload is the job id.
        auto const * data = static_cast<struct mg_str*>(ev_data);
        if (data != nullptr && data->len == sizeof(uint64_t)) {
            uint64_t job_id = 0;
            std::memcpy(&job_id, data->buf, sizeof(job_id));
            static_cast<WebServer*>(c->fn_data)->finish_oidc_job(c, job_id);
        }
        return;
    }
    if (ev != MG_EV_HTTP_MSG || c->fn_data == nullptr) {
        if (ev == MG_EV_CLOSE || ev == MG_EV_ERROR) {
            static_cast<WebServer*>(c->fn_data)->sse_registry_.unregister_connection(c);
        }
        return;
    }
    auto* self = static_cast<WebServer*>(c->fn_data);
    self->handle_request(c, static_cast<struct mg_http_message*>(ev_data));
}

bool WebServer::session_for(
    struct mg_http_message* hm, std::string& csrf_out, std::string& token_out, int* user_id_out, std::string* role_out)
{
    if (!auth_) {
        return false;
    }
    std::string_view const name = config_.web.secure_cookies ? kSecureSessionCookie : kSessionCookie;
    token_out                   = cookie_value(hm, name);
    return auth_->validate_session(token_out, csrf_out, user_id_out, role_out);
}

bool WebServer::require_recent_auth(
    struct mg_connection* c,
    struct mg_http_message* hm,
    std::string const & csrf,
    std::string const & token,
    int user_id,
    std::string_view next)
{
    (void)hm;
    (void)user_id;
    if (auth_ && auth_->recently_reverified(token)) {
        return true;
    }
    send_html(c, 403, reverify_page(csrf, next, "Please verify your password to continue"));
    return false;
}

bool WebServer::role_allows(std::string_view role, std::string_view minimum)
{
    auto const rank = [](std::string_view value) {
        if (value == "admin") {
            return 3;
        }
        if (value == "operator") {
            return 2;
        }
        if (value == "viewer") {
            return 1;
        }
        return 0;
    };
    return rank(role) >= rank(minimum) && rank(role) > 0;
}

std::string WebServer::oidc_redirect_uri(struct mg_connection const * c, struct mg_http_message* hm) const
{
    if (!config_.auth.external_base_url.empty()) {
        return config_.auth.external_base_url + "/login/oauth_redirect";
    }
    std::string scheme    = "http";
    std::string authority = "127.0.0.1:" + std::to_string(port());
    if (struct mg_str const * host = mg_http_get_header(hm, "Host"); host != nullptr && host->len > 0) {
        std::string const value(host->buf, host->len);
        if (valid_host_header(value)) {
            authority = value;
        }
    }
    // Forwarded headers are only honored when the peer is a configured proxy;
    // otherwise any client could rewrite the redirect URI.
    if (ipv4_in_cidrs(remote_ip(c), config_.auth.trusted_proxies)) {
        if (struct mg_str const * forwarded_host = mg_http_get_header(hm, "X-Forwarded-Host");
            forwarded_host != nullptr && forwarded_host->len > 0) {
            std::string const value(forwarded_host->buf, forwarded_host->len);
            if (valid_host_header(value)) {
                authority = value;
            }
        }
        if (struct mg_str const * forwarded_proto = mg_http_get_header(hm, "X-Forwarded-Proto");
            forwarded_proto != nullptr && forwarded_proto->len > 0) {
            std::string const value(forwarded_proto->buf, forwarded_proto->len);
            if (value == "http" || value == "https") {
                scheme = value;
            }
        }
    }
    return scheme + "://" + authority + "/login/oauth_redirect";
}

void WebServer::purge_oidc_states()
{
    auto const now = std::chrono::steady_clock::now();
    for (auto it = oidc_states_.begin(); it != oidc_states_.end();) {
        if (now - it->second.created_at > std::chrono::minutes(10)) {
            it = oidc_states_.erase(it);
        } else {
            ++it;
        }
    }
}

void WebServer::post_oidc_job(struct mg_connection* c, OidcJob job)
{
    {
        std::scoped_lock const lock(oidc_job_mutex_);
        // Results whose connection vanished before the wakeup are unreachable;
        // drop them so a closed tab cannot leak memory.
        auto const now = std::chrono::steady_clock::now();
        for (auto it = oidc_results_.begin(); it != oidc_results_.end();) {
            if (now - it->second.created_at > std::chrono::minutes(10)) {
                it = oidc_results_.erase(it);
            } else {
                ++it;
            }
        }
        if (oidc_tasks_.size() >= kMaxOidcPendingJobs) {
            send_reply(c, 503, kTextHeaders, "Too many pending OIDC requests");
            return;
        }
        oidc_tasks_.emplace(++oidc_job_serial_, OidcPendingJob{.conn_id = c->id, .job = std::move(job)});
    }
    oidc_job_cv_.notify_one();
}

void WebServer::oidc_worker_loop()
{
    for (;;) {
        uint64_t id = 0;
        OidcPendingJob job;
        {
            std::unique_lock<std::mutex> lock(oidc_job_mutex_);
            oidc_job_cv_.wait(lock, [this] {
                return stop_.load() || !oidc_tasks_.empty();
            });
            if (stop_.load()) {
                return;
            }
            auto const it = oidc_tasks_.begin();
            id            = it->first;
            job           = std::move(it->second);
            oidc_tasks_.erase(it);
        }
        OidcJobResult result;
        try {
            result = job.job();
        } catch (std::exception const &) {
            result = OidcJobResult{.status = 502, .headers = std::string(kTextHeaders), .body = "OIDC request failed"};
        }
        {
            std::scoped_lock const lock(oidc_job_mutex_);
            oidc_results_.emplace(
                id, OidcPendingResult{.result = std::move(result), .created_at = std::chrono::steady_clock::now()});
        }
        // Wakes the originating connection with MG_EV_WAKEUP; the poll thread
        // then writes the reply, so mg_printf only ever runs on its own thread.
        (void)mg_wakeup(&mgr_, static_cast<unsigned long>(job.conn_id), &id, sizeof(id)); // NOLINT(runtime/int)
    }
}

void WebServer::finish_oidc_job(struct mg_connection* c, uint64_t job_id)
{
    OidcJobResult result;
    {
        std::scoped_lock const lock(oidc_job_mutex_);
        auto const it = oidc_results_.find(job_id);
        if (it == oidc_results_.end()) {
            return;
        }
        result = std::move(it->second.result);
        oidc_results_.erase(it);
    }
    auth_log(
        "login_oidc",
        result.status == 303 ? "success" : "failure",
        "",
        remote_ip(c),
        "oauth_redirect status=" + std::to_string(result.status));
    send_reply(c, result.status, result.headers, result.body);
}

OidcJobResult WebServer::oidc_start_job(OidcProvider const & provider, std::string const & redirect_uri)
{
    try {
        auto const discovery = OidcHelper::fetch_discovery(provider.issuer);
        if (discovery.issuer != provider.issuer) {
            throw std::runtime_error("OIDC issuer mismatch");
        }
        auto const [verifier, challenge] = OidcHelper::generate_pkce();
        auto const state                 = OidcHelper::generate_state();
        auto const nonce                 = OidcHelper::generate_nonce();
        std::string scopes;
        for (auto const & scope : provider.scopes) {
            if (!scopes.empty()) {
                scopes += ' ';
            }
            scopes += scope;
        }
        std::string const auth_url =
            discovery.authorization_endpoint + "?response_type=code&client_id=" + urlencode(provider.client_id) +
            "&redirect_uri=" + urlencode(redirect_uri) + "&scope=" + urlencode(scopes) + "&state=" + urlencode(state) +
            "&nonce=" + urlencode(nonce) + "&code_challenge=" + urlencode(challenge) + "&code_challenge_method=S256";
        {
            std::scoped_lock const lock(oidc_state_mutex_);
            purge_oidc_states();
            if (oidc_states_.size() >= kMaxOidcStates) {
                return OidcJobResult{
                    .status = 503, .headers = std::string(kTextHeaders), .body = "Too many pending OIDC logins"};
            }
            oidc_states_[state] = OidcFlowState{
                .code_verifier = verifier,
                .nonce         = nonce,
                .provider_name = provider.name,
                .redirect_uri  = redirect_uri,
                .created_at    = std::chrono::steady_clock::now()};
        }
        return OidcJobResult{.status = 303, .headers = redirect_headers(auth_url), .body = "See Other"};
    } catch (std::exception const &) {
        return OidcJobResult{.status = 502, .headers = std::string(kTextHeaders), .body = "OIDC provider unavailable"};
    }
}

OidcJobResult WebServer::oidc_callback_job(
    OidcProvider const & provider, OidcFlowState const & flow, std::string const & code, bool secure_cookies)
{
    try {
        auto const discovery = OidcHelper::fetch_discovery(provider.issuer);
        if (discovery.issuer != provider.issuer) {
            throw std::runtime_error("OIDC issuer mismatch");
        }
        auto const tokens = OidcHelper::exchange_code(
            discovery.token_endpoint,
            provider.client_id,
            provider.client_secret,
            flow.redirect_uri,
            code,
            flow.code_verifier);
        if (!tokens.error.empty() || tokens.id_token.empty()) {
            return OidcJobResult{
                .status = 400, .headers = std::string(kTextHeaders), .body = "OIDC token exchange failed"};
        }
        auto const jwks = OidcHelper::http_get(discovery.jwks_uri);
        auto const validated =
            OidcHelper::validate_id_token(tokens.id_token, provider.issuer, provider.client_id, flow.nonce, jwks);
        if (!validated.valid) {
            return OidcJobResult{.status = 401, .headers = std::string(kTextHeaders), .body = "Invalid ID token"};
        }
        std::string const identity = "oidc|" + provider.issuer + "|" + validated.subject;
        auto const user            = auth_->user_for_identity(identity);
        if (!user) {
            return OidcJobResult{
                .status = 403, .headers = std::string(kTextHeaders), .body = "Identity not authorized"};
        }
        std::string const token = auth_->issue_session(user->id);
        // Same destination rule as local login: a bootstrap admin must set a
        // password before reaching the admin area.
        char const * destination = auth_->must_change_password(user->id) ? "/admin/password" : "/";
        return OidcJobResult{
            .status  = 303,
            .headers = redirect_headers(destination, session_cookie_header(secure_cookies, token, 1800)),
            .body    = "See Other"};
    } catch (std::exception const &) {
        return OidcJobResult{.status = 502, .headers = std::string(kTextHeaders), .body = "OIDC exchange failed"};
    }
}

void WebServer::handle_request(struct mg_connection* c, struct mg_http_message* hm)
{
    // This callback runs on the server thread: an exception escaping it would
    // reach std::terminate and take the whole process down. Guard the complete
    // request, including randomness failures in random_hex() and SQLite errors
    // raised by the managers.
    try {
        dispatch_request(c, hm);
    } catch (std::exception const & error) {
        // Details go to the operator log; the client gets a generic message.
        std::cerr << "pinghq: request failed: " << sanitize_log_field(error.what()) << '\n';
        send_reply(c, 500, kTextHeaders, "Internal server error");
    }
}

void WebServer::dispatch_request(struct mg_connection* c, struct mg_http_message* hm)
{
    std::string_view const method = as_view(hm->method);
    std::string_view const uri    = as_view(hm->uri);

    // Query strings are ignored for routing.
    std::string_view const path = uri.substr(0, uri.find('?'));

    // Versioned JSON API: routed before the legacy method check; unknown
    // /api/v1/* paths get a JSON 404. Legacy routing below is unchanged.
    if (is_v1_path(path)) {
        // Bound the whole v1 surface per client address (OWASP API4). The
        // key is the socket peer: behind a reverse proxy all clients share
        // the proxy's address, exactly like the login limiter.
        if (auth_) {
            std::string const ip = remote_ip(c);
            if (auth_->rate_limited("api", ip)) {
                std::string const headers = std::string(kJsonHeaders) + "Retry-After: 60\r\n";
                send_reply(c, 429, headers, json_error(429, "rate_limited", "Too many requests"));
                return;
            }
            auth_->record_attempt("api", ip);
        }
        dispatch_v1(c, hm, method, path);
        return;
    }

    if (method != "GET" && method != "POST") {
        std::string const headers = std::string(kTextHeaders) + "Allow: GET, POST\r\n";
        send_reply(c, 405, headers, "Method not allowed");
        return;
    }

    if (method == "POST") {
        handle_post(c, hm, method, path);
        return;
    }

    if (path == "/login/oidc") {
        std::string const provider_name = query_value(as_view(hm->query), "provider");
        auto const provider = std::ranges::find_if(config_.auth.oidc_providers, [&](OidcProvider const & item) {
            return item.name == provider_name;
        });
        if (provider_name.empty() || provider == config_.auth.oidc_providers.end()) {
            send_reply(c, 400, kTextHeaders, "Unknown OIDC provider");
            return;
        }
        // The discovery fetch blocks, so it runs on a worker. provider is
        // copied because config_ can change while the job runs.
        std::string const redirect = oidc_redirect_uri(c, hm);
        post_oidc_job(c, [this, provider_copy = *provider, redirect] {
            return oidc_start_job(provider_copy, redirect);
        });
        return;
    }

    if (path == "/login/oauth_redirect") {
        std::string const code  = query_value(as_view(hm->query), "code");
        std::string const state = query_value(as_view(hm->query), "state");
        std::string const error = query_value(as_view(hm->query), "error");
        if (code.empty() || state.empty() || !error.empty()) {
            send_reply(c, 400, kTextHeaders, "Invalid OIDC callback");
            return;
        }
        OidcFlowState flow;
        {
            std::scoped_lock const lock(oidc_state_mutex_);
            purge_oidc_states();
            auto const it = oidc_states_.find(state);
            if (it == oidc_states_.end()) {
                send_reply(c, 400, kTextHeaders, "Invalid OIDC state");
                return;
            }
            flow = it->second;
            oidc_states_.erase(it); // single use: replaying the state must fail
        }
        auto const provider = std::ranges::find_if(config_.auth.oidc_providers, [&](OidcProvider const & item) {
            return item.name == flow.provider_name;
        });
        if (provider == config_.auth.oidc_providers.end()) {
            send_reply(c, 400, kTextHeaders, "Unknown OIDC provider");
            return;
        }
        bool const secure_cookies = config_.web.secure_cookies;
        post_oidc_job(c, [this, provider_copy = *provider, flow, code, secure_cookies] {
            return oidc_callback_job(provider_copy, flow, code, secure_cookies);
        });
        return;
    }

    if (path == "/login") {
        std::string csrf;
        std::string token;
        int user_id = 0;
        if (session_for(hm, csrf, token, &user_id)) {
            char const * destination = auth_->must_change_password(user_id) ? "/admin/password" : "/";
            send_reply(c, 303, redirect_headers(destination), "See Other");
        } else {
            std::string const nonce = random_hex(16);
            send_html(c, 200, login_page(nonce, config_), nonce_cookie_header(nonce));
        }
        return;
    }

    // Config dashboard - uses require_admin_config which redirects to /admin/password if needed
    if (path == "/admin/config") {
        std::string csrf;
        if (!require_admin_config(c, hm, csrf)) {
            return; // redirect already sent
        }
        send_html(c, 200, render_config_dashboard(csrf));
        return;
    }

    if (path == "/admin/password" || path.starts_with("/admin/") || path.starts_with("/incident/")) {
        std::string csrf;
        std::string token;
        int user_id = 0;
        std::string role;
        if (!session_for(hm, csrf, token, &user_id, &role)) {
            // Admin pages send the browser to the login form; incident API
            // reads are JSON endpoints and report 401 instead.
            if (path.starts_with("/incident/")) {
                send_reply(c, 401, kTextHeaders, "Authentication required");
            } else {
                send_reply(c, 303, redirect_headers("/login"), "See Other");
            }
            return;
        }
        if (auth_->must_change_password(user_id) && path != "/admin/password") {
            send_reply(c, 403, kTextHeaders, "Password change required");
            return;
        }
        // Config, user and identity pages are admin-only; incident routes need
        // operator; history and password are open to every role.
        if (path.starts_with("/admin/config") || path.starts_with("/admin/users") ||
            path.starts_with("/admin/identities")) {
            if (!role_allows(role, "admin")) {
                send_reply(c, 403, kTextHeaders, "Administrator role required");
                return;
            }
        }
        // Reads under /incident/ (the list) are open to every role; mutations
        // are gated in the POST block.
        if (path == "/admin/password") {
            send_html(c, 200, password_page(csrf, auth_->list_sessions(user_id, token)));
            return;
        }
        if (path == "/admin/reverify") {
            send_html(c, 200, reverify_page(csrf, sanitize_next(query_value(as_view(hm->query), "next")), ""));
            return;
        }
        if (path == "/admin/identities") {
            send_html(c, 200, render_identities_page(csrf));
            return;
        }
        if (path == "/admin/history") {
            send_html(c, 200, render_history_page(csrf));
            return;
        }
        if (path == "/admin/analytics") {
            FormParams params;
            std::string_view const query = as_view(hm->query);
            if (!query.empty() && parse_form(query, params) != FormResult::Ok) {
                send_reply(c, 400, kTextHeaders, "Invalid query string");
                return;
            }
            AnalyticsWindow window;
            std::string error;
            if (!parse_analytics_window(form_value(params, "from"), form_value(params, "to"), window, error)) {
                send_reply(c, 400, kTextHeaders, error);
                return;
            }
            auto const report = compute_analytics(*db_, history_db_ ? &*history_db_ : nullptr, service_pairs(), window);
            send_html(c, 200, render_analytics_page(report, csrf));
            return;
        }
        if (path == "/admin/users") {
            send_html(c, 200, render_users_page(csrf));
            return;
        }
        if (path == "/incident/list") {
            send_reply(c, 200, kJsonHeaders, incidents_json(incidents_->list(false)));
            return;
        }
        // GET /admin/config/services - List services
        if (path == "/admin/config/services") {
            send_html(c, 200, render_services_list(csrf));
            return;
        }
        // GET /admin/config/services/new - New service form
        if (path == "/admin/config/services/new") {
            FormParams const empty_form;
            send_html(c, 200, render_service_form(empty_form, "", "", csrf, false, ""));
            return;
        }
        // GET /admin/config/services/{id}/edit - Edit service form
        if (path.starts_with("/admin/config/services/") && path.ends_with("/edit")) {
            std::string_view const path_view = path;
            std::string_view const prefix    = "/admin/config/services/";
            std::string_view const suffix    = "/edit";
            std::string service_id(path_view.substr(prefix.size(), path_view.size() - prefix.size() - suffix.size()));

            // Find service
            auto it = std::ranges::find_if(config_.services, [&service_id](std::shared_ptr<Service> const & svc) {
                return svc->id == service_id;
            });
            if (it == config_.services.end()) {
                send_reply(c, 404, kTextHeaders, "Service not found");
                return;
            }

            // Helper to get type name
            auto get_type_name = [](CheckType type) -> std::string {
                switch (type) {
                case CheckType::Http:
                    return "http";
                case CheckType::Tcp:
                    return "tcp";
                case CheckType::Icmp:
                    return "icmp";
                case CheckType::Custom:
                    return "custom";
                }
                return "http";
            };

            // Populate form with current values
            FormParams values;
            values["id"]               = (*it)->id;
            values["name"]             = (*it)->name;
            values["type"]             = get_type_name((*it)->type);
            values["target"]           = (*it)->target;
            values["interval_seconds"] = std::to_string((*it)->interval);
            values["timeout_seconds"]  = std::to_string((*it)->timeout);
            values["maintenance"]      = (*it)->maintenance ? "on" : "";

            send_html(c, 200, render_service_form(values, "", "", csrf, true, service_id));
            return;
        }

        // GET /admin/config/alerts - Alerts form
        if (path == "/admin/config/alerts") {
            // Populate form with current config values (secrets masked in render_config_form)
            FormParams values;
            values["enabled"]         = config_.alerts.enabled ? "on" : "";
            values["webhook_url"]     = config_.alerts.webhook_url;
            values["on_down"]         = config_.alerts.on_down ? "on" : "";
            values["on_recovery"]     = config_.alerts.on_recovery ? "on" : "";
            values["on_maintenance"]  = config_.alerts.on_maintenance ? "on" : "";
            values["timeout_seconds"] = std::to_string(config_.alerts.timeout_seconds);
            values["max_retries"]     = std::to_string(config_.alerts.max_retries);
            values["email.enabled"]   = config_.alerts.email.enabled ? "on" : "";
            values["email.starttls"]  = config_.alerts.email.starttls ? "on" : "";
            values["email.smtp_url"]  = config_.alerts.email.smtp_url;
            values["email.from"]      = config_.alerts.email.from;
            values["email.to"]        = config_.alerts.email.to;
            values["email.username"]  = config_.alerts.email.username;
            values["email.password"]  = config_.alerts.email.password;

            send_html(c, 200, render_config_form("alerts", values, "", "", csrf));
            return;
        }

        // GET /admin/config/web - Web server form
        if (path == "/admin/config/web") {
            // Check for restart banner in query params
            std::string_view query = as_view(hm->query);
            std::string restart_banner;
            if (!query.empty()) {
                if (query.starts_with('?')) {
                    query.remove_prefix(1);
                }
                FormParams params;
                if (parse_form(query, params) == FormResult::Ok) {
                    auto it = params.find("restart");
                    if (it != params.end()) {
                        restart_banner = it->second;
                    }
                }
            }

            // Populate form with current config values
            FormParams values;
            values["enabled"]         = config_.web.enabled ? "on" : "";
            values["bind"]            = config_.web.bind;
            values["port"]            = std::to_string(config_.web.port);
            values["static_dir"]      = config_.web.static_dir;
            values["refresh_seconds"] = std::to_string(config_.web.refresh_seconds);
            values["secure_cookies"]  = config_.web.secure_cookies ? "on" : "";
            values["allowed_origin"]  = config_.web.allowed_origin;

            // Render form with restart banner if present
            if (!restart_banner.empty()) {
                send_html(c, 200, render_config_form("web", values, "restart_banner", restart_banner, csrf));
            } else {
                send_html(c, 200, render_config_form("web", values, "", "", csrf));
            }
            return;
        }

        // GET /admin/config/history - History retention form
        if (path == "/admin/config/history") {
            FormParams values;
            values["check_history_retention_days"] = std::to_string(config_.history.check_history_retention_days);
            values["max_check_results"]            = std::to_string(config_.history.max_check_results);
            values["cleanup_interval_seconds"]     = std::to_string(config_.history.cleanup_interval_seconds);

            send_html(c, 200, render_config_form("history", values, "", "", csrf));
            return;
        }

        // GET /admin/config/flap - Flap detection form
        if (path == "/admin/config/flap") {
            FormParams values;
            values["enabled"]           = config_.flap.enabled ? "on" : "";
            values["window_seconds"]    = std::to_string(config_.flap.window_seconds);
            values["start_threshold"]   = std::to_string(config_.flap.start_threshold);
            values["stability_seconds"] = std::to_string(config_.flap.stability_seconds);

            send_html(c, 200, render_config_form("flap", values, "", "", csrf));
            return;
        }

        // Unknown incident/admin paths fall through to the 404 below.
    }

    int status           = 200;
    char const * headers = kTextHeaders;
    std::string body;
    Asset asset;
    if (path == "/" || path == "/status" || path == "/status.html") {
        std::string csrf;
        std::string token;
        int user_id = 0;
        // Incident forms are only embedded for a fully provisioned admin;
        // the anonymous dashboard stays identical to the public status page.
        bool const authenticated = session_for(hm, csrf, token, &user_id) && !auth_->must_change_password(user_id);
        send_html(
            c,
            200,
            renderer_.render_html(
                storage_,
                config_.web.refresh_seconds,
                authenticated ? incidents_->list(true) : std::vector<IncidentSnapshot>{},
                authenticated ? std::string_view(csrf) : std::string_view{}));
        return;
    } else if (path == "/status.json" || path == "/api/status") {
        headers = kJsonHeaders;
        body    = renderer_.render_json(storage_);
    } else if (path == "/metrics") {
        headers = kMetricsHeaders;
        body    = render_metrics(storage_);
    } else if (
        path.starts_with(kAssetsPrefix) &&
        load_asset(config_.web.static_dir, path.substr(kAssetsPrefix.size()), asset)) {
        std::string const asset_headers =
            "Content-Type: " + asset.content_type + "\r\nX-Content-Type-Options: nosniff\r\n";
        send_reply(c, 200, asset_headers, asset.body);
        return;
    } else {
        status = 404;
        body   = "Not found";
    }
    send_reply(c, status, headers, body);
}

void WebServer::handle_post(
    struct mg_connection* c, struct mg_http_message* hm, std::string_view method, std::string_view path)
{
    std::string_view const body = as_view(hm->body);
    if (body.size() > kMaxFormBytes) {
        send_reply(c, 413, kTextHeaders, "Request entity too large");
        return;
    }
    mg_str const * content_type    = mg_http_get_header(hm, "Content-Type");
    std::string const type         = content_type == nullptr ? std::string{} : std::string(as_view(*content_type));
    std::string const lowered_type = to_lower_ascii(type);
    if (!body.empty() && !lowered_type.starts_with(std::string(kFormContentType))) {
        send_reply(c, 400, kTextHeaders, "Unsupported content type");
        return;
    }
    FormParams form;
    FormResult const parsed = parse_form(body, form);
    if (parsed == FormResult::TooLarge) {
        send_reply(c, 413, kTextHeaders, "Request entity too large");
        return;
    }
    if (parsed == FormResult::Invalid) {
        send_reply(c, 400, kTextHeaders, "Invalid form encoding");
        return;
    }

    std::string const ip = remote_ip(c);
    if (path == "/login") {
        if (auth_->rate_limited("login", ip)) {
            auth_log("rate_limit", "limited", form_value(form, "username"), ip, "POST /login");
            send_reply(c, 403, kTextHeaders, "Too many login attempts");
            return;
        }
        std::string const nonce = cookie_value(hm, kLoginNonceCookie);
        // Double-submit: the HttpOnly nonce cookie must match the hidden
        // field emitted by GET /login, compared in constant time.
        if (nonce.empty() || !constant_time_equals(nonce, form_value(form, "csrf"))) {
            auth_log("csrf", "denied", form_value(form, "username"), ip, "POST /login");
            send_reply(c, 403, kTextHeaders, "Invalid CSRF token");
            return;
        }
        auto const user = auth_->authenticate(form_value(form, "username"), form_value(form, "password"));
        if (!user) {
            auth_->record_attempt("login", ip);
            auth_log("login", "failure", form_value(form, "username"), ip, "POST /login");
            send_reply(c, 401, kTextHeaders, "Invalid credentials");
            return;
        }
        auth_log("login", "success", user->username, ip, "POST /login");
        std::string const token = auth_->issue_session(user->id);
        // A first-time admin must land on the change form; redirecting to
        // the public dashboard would hide the forced password change.
        char const * destination  = auth_->must_change_password(user->id) ? "/admin/password" : "/";
        std::string const headers = redirect_headers(
            destination,
            session_cookie_header(config_.web.secure_cookies, token, 1800) + nonce_cookie_header({}, true));
        send_reply(c, 303, headers, "See Other");
        return;
    }

    if (path == "/logout") {
        std::string csrf;
        std::string token;
        int user_id = 0;
        if (!session_for(hm, csrf, token, &user_id)) {
            send_reply(c, 401, kTextHeaders, "Authentication required");
            return;
        }
        // Every POST, including logout, needs a constant-time CSRF match.
        if (!constant_time_equals(form_value(form, "csrf"), csrf)) {
            send_reply(c, 403, kTextHeaders, "Invalid CSRF token");
            return;
        }
        auth_log("logout", "success", username_of(*auth_, user_id), ip, "POST /logout");
        auth_->delete_session(token);
        send_reply(
            c, 303, redirect_headers("/login", session_cookie_header(config_.web.secure_cookies, "", 0)), "See Other");
        return;
    }

    if (path.starts_with("/admin/") || path.starts_with("/incident/")) {
        std::string csrf;
        std::string token;
        int user_id = 0;
        std::string role;
        if (!session_for(hm, csrf, token, &user_id, &role)) {
            send_reply(c, 401, kTextHeaders, "Authentication required");
            return;
        }
        if (auth_->must_change_password(user_id) && path != "/admin/password") {
            send_reply(c, 403, kTextHeaders, "Password change required");
            return;
        }
        if (path == "/admin/password") {
            // CSRF is mandatory on every POST, including the forced first
            // change: the password form already carries the session token.
            std::string const submitted = form_value(form, "csrf");
            if (!constant_time_equals(submitted, csrf)) {
                auth_log("csrf", "denied", username_of(*auth_, user_id), ip, "POST /admin/password");
                send_reply(c, 403, kTextHeaders, "Invalid CSRF token");
                return;
            }
            if (!auth_->change_password(
                    user_id, form_value(form, "current_password"), form_value(form, "new_password"))) {
                auth_log("password_change", "failure", username_of(*auth_, user_id), ip, "POST /admin/password");
                send_reply(c, 400, kTextHeaders, "Password rejected");
                return;
            }
            auth_log("password_change", "success", username_of(*auth_, user_id), ip, "POST /admin/password");
            send_reply(
                c,
                303,
                redirect_headers("/login", session_cookie_header(config_.web.secure_cookies, "", 0)),
                "See Other");
            return;
        }
        // Step-up re-verification: any role may confirm its password. It uses
        // the same authenticate() path as login (uniform error, dummy hash for
        // unknown users) with its own rate-limit bucket.
        if (path == "/admin/reverify") {
            if (!constant_time_equals(form_value(form, "csrf"), csrf)) {
                auth_log("csrf", "denied", username_of(*auth_, user_id), ip, "POST /admin/reverify");
                send_reply(c, 403, kTextHeaders, "Invalid CSRF token");
                return;
            }
            if (auth_->rate_limited("reverify", ip)) {
                auth_log("rate_limit", "limited", username_of(*auth_, user_id), ip, "POST /admin/reverify");
                send_reply(c, 403, kTextHeaders, "Too many attempts");
                return;
            }
            auto const info            = auth_->user(user_id);
            std::string const username = info ? info->username : std::string{};
            if (!auth_->authenticate(username, form_value(form, "password"))) {
                auth_->record_attempt("reverify", ip);
                auth_log("reverify", "failure", username, ip, "POST /admin/reverify");
                send_html(c, 401, reverify_page(csrf, sanitize_next(form_value(form, "next")), "Invalid password"));
                return;
            }
            auth_->mark_reverified(token);
            auth_log("reverify", "success", username, ip, "POST /admin/reverify");
            send_reply(c, 303, redirect_headers(sanitize_next(form_value(form, "next"))), "See Other");
            return;
        }
        // Session management of the signed-in user: revoking a session is
        // sensitive, so it needs a recent re-verification (ASVS V7.5.2).
        if (path == "/admin/sessions/revoke" || path == "/admin/sessions/revoke-others") {
            if (!constant_time_equals(form_value(form, "csrf"), csrf)) {
                send_reply(c, 403, kTextHeaders, "Invalid CSRF token");
                return;
            }
            if (!require_recent_auth(c, hm, csrf, token, user_id, "/admin/password")) {
                return;
            }
            if (path == "/admin/sessions/revoke") {
                int id = 0;
                if (!parse_positive_int(form_value(form, "id"), id)) {
                    send_reply(c, 400, kTextHeaders, "Invalid session id");
                    return;
                }
                (void)auth_->revoke_session(user_id, id);
            } else {
                (void)auth_->revoke_other_sessions(user_id, token);
            }
            send_reply(c, 303, redirect_headers("/admin/password"), "See Other");
            return;
        }
        // Role gates: configuration/user/identity management is admin-only,
        // incident mutations need operator, everything else viewer.
        if (path.starts_with("/admin/") && !role_allows(role, "admin")) {
            send_reply(c, 403, kTextHeaders, "Administrator role required");
            return;
        }
        if (path.starts_with("/incident/") && !role_allows(role, "operator")) {
            send_reply(c, 403, kTextHeaders, "Operator role required");
            return;
        }

        // Config section POST handlers
        if (path.starts_with("/admin/config/")) {
            // CSRF validation
            std::string const submitted = form_value(form, "csrf");
            if (!constant_time_equals(submitted, csrf)) {
                send_reply(c, 403, kTextHeaders, "Invalid CSRF token");
                return;
            }
            if (!require_recent_auth(c, hm, csrf, token, user_id)) {
                return;
            }

            // POST /admin/config/services/new - Create new service
            if (path == "/admin/config/services/new") {
                FormParams values;
                values["id"]               = form_value(form, "id");
                values["name"]             = form_value(form, "name");
                values["type"]             = form_value(form, "type");
                values["target"]           = form_value(form, "target");
                values["interval_seconds"] = form_value(form, "interval_seconds");
                values["timeout_seconds"]  = form_value(form, "timeout_seconds");
                values["maintenance"]      = form_value(form, "maintenance");

                // Validate using Config::validate_from_form
                auto validation = validate_from_form(values);
                if (!validation.ok) {
                    send_html(
                        c,
                        200,
                        render_service_form(values, validation.error_field, validation.error_message, csrf, false, ""));
                    return;
                }

                // Check for duplicate ID
                std::string new_id = form_value(form, "id");
                if (std::ranges::any_of(config_.services, [&new_id](std::shared_ptr<Service> const & svc) {
                        return svc->id == new_id;
                    })) {
                    send_html(c, 200, render_service_form(values, "id", "Service ID is a duplicate", csrf, false, ""));
                    return;
                }

                // Create new service
                auto new_service  = std::make_shared<Service>();
                new_service->id   = new_id;
                new_service->name = form_value(form, "name");
                // Parse type
                std::string const type_str = form_value(form, "type");
                if (type_str == "http") {
                    new_service->type = CheckType::Http;
                } else if (type_str == "tcp") {
                    new_service->type = CheckType::Tcp;
                } else if (type_str == "icmp") {
                    new_service->type = CheckType::Icmp;
                } else if (type_str == "custom") {
                    new_service->type = CheckType::Custom;
                }
                new_service->target            = form_value(form, "target");
                new_service->interval          = std::stoi(form_value(form, "interval_seconds"));
                new_service->timeout           = std::stoi(form_value(form, "timeout_seconds"));
                new_service->failure_threshold = 2; // default
                new_service->method            = "GET";
                new_service->port              = -1;
                std::string const maintenance  = form_value(form, "maintenance");
                new_service->maintenance       = (maintenance == "on" || maintenance == "true");
                new_service->is_in_maintenance = new_service->maintenance;

                // Add to config and persist
                Config new_config = config_;
                new_config.services.push_back(new_service);

                if (write_config_atomic(new_config, "services")) {
                    config_ = std::move(new_config);
                    send_reply(c, 303, redirect_headers("/admin/config/services"), "See Other");
                } else {
                    send_reply(c, 500, kTextHeaders, "Failed to write config");
                }
                return;
            }

            // POST /admin/config/services/{id}/edit - Update service
            if (path.starts_with("/admin/config/services/") && path.ends_with("/edit")) {
                std::string_view const path_view = path;
                std::string_view const prefix    = "/admin/config/services/";
                std::string_view const suffix    = "/edit";
                std::string service_id(
                    path_view.substr(prefix.size(), path_view.size() - prefix.size() - suffix.size()));

                std::cerr << "DEBUG services edit: service_id=" << service_id << '\n';

                // Find service
                auto it = std::ranges::find_if(
                    config_.services,

                    [&service_id](std::shared_ptr<Service> const & svc) {
                        return svc->id == service_id;
                    });
                if (it == config_.services.end()) {
                    send_reply(c, 404, kTextHeaders, "Service not found");
                    return;
                }

                FormParams values;
                values["id"]               = service_id;
                values["name"]             = form_value(form, "name");
                values["type"]             = form_value(form, "type");
                values["target"]           = form_value(form, "target");
                values["interval_seconds"] = form_value(form, "interval_seconds");
                values["timeout_seconds"]  = form_value(form, "timeout_seconds");
                values["maintenance"]      = form_value(form, "maintenance");

                std::cerr << "DEBUG services edit: values:";
                for (auto const& [k, v] : values) {
                    std::cerr << " " << k << "=" << v;
                }
                std::cerr << '\n';

                // Validate using Config::validate_from_form
                auto validation = validate_from_form(values);
                if (!validation.ok) {
                    std::cerr << "DEBUG services edit validation failed: field=" << validation.error_field
                              << " message=" << validation.error_message << '\n';
                    send_html(
                        c,
                        200,
                        render_service_form(
                            values, validation.error_field, validation.error_message, csrf, true, service_id));
                    return;
                }

                // Update service
                Config new_config = config_;
                auto config_it =
                    std::ranges::find_if(new_config.services, [&service_id](std::shared_ptr<Service> const & svc) {
                        return svc->id == service_id;
                    });
                if (config_it != new_config.services.end()) {
                    (*config_it)->name = form_value(form, "name");
                    // Parse type
                    std::string const type_str = form_value(form, "type");
                    if (type_str == "http") {
                        (*config_it)->type = CheckType::Http;
                    } else if (type_str == "tcp") {
                        (*config_it)->type = CheckType::Tcp;
                    } else if (type_str == "icmp") {
                        (*config_it)->type = CheckType::Icmp;
                    } else if (type_str == "custom") {
                        (*config_it)->type = CheckType::Custom;
                    }
                    (*config_it)->target            = form_value(form, "target");
                    (*config_it)->interval          = std::stoi(form_value(form, "interval_seconds"));
                    (*config_it)->timeout           = std::stoi(form_value(form, "timeout_seconds"));
                    std::string const maintenance   = form_value(form, "maintenance");
                    (*config_it)->maintenance       = (maintenance == "on" || maintenance == "true");
                    (*config_it)->is_in_maintenance = (*config_it)->maintenance || (*config_it)->incident_maintenance;
                }

                if (write_config_atomic(new_config, "services")) {
                    config_ = std::move(new_config);
                    send_reply(c, 303, redirect_headers("/admin/config/services"), "See Other");
                } else {
                    send_reply(c, 500, kTextHeaders, "Failed to write config");
                }
                return;
            }

            // POST /admin/config/services/{id}/delete - Delete service
            if (path.starts_with("/admin/config/services/") && path.ends_with("/delete")) {
                std::string_view const path_view = path;
                std::string_view const prefix    = "/admin/config/services/";
                std::string_view const suffix    = "/delete";
                std::string service_id(
                    path_view.substr(prefix.size(), path_view.size() - prefix.size() - suffix.size()));

                std::cerr << "DEBUG services delete: service_id=" << service_id << '\n';

                // Find service
                auto it = std::ranges::find_if(
                    config_.services,

                    [&service_id](std::shared_ptr<Service> const & svc) {
                        return svc->id == service_id;
                    });
                if (it == config_.services.end()) {
                    send_reply(c, 404, kTextHeaders, "Service not found");
                    return;
                }

                // Create new config without the service
                Config new_config = config_;
                std::erase_if(new_config.services, [&service_id](std::shared_ptr<Service> const & svc) {
                    return svc->id == service_id;
                });

                std::cerr << "DEBUG services delete: writing config, services count=" << new_config.services.size()
                          << '\n';

                if (write_config_atomic(new_config, "services")) {
                    config_ = std::move(new_config);
                    send_reply(c, 303, redirect_headers("/admin/config/services"), "See Other");
                } else {
                    std::cerr << "DEBUG services delete: write_config_atomic failed" << '\n';
                    send_reply(c, 500, kTextHeaders, "Failed to write config");
                }
                return;
            }

            // POST /admin/config/alerts - Update alerts config
            if (path == "/admin/config/alerts" && method == "POST") {
                // CSRF validation (submitted already validated at line 1570)
                if (!constant_time_equals(submitted, csrf)) {
                    send_reply(c, 403, kTextHeaders, "Invalid CSRF token");
                    return;
                }

                // Parse form values
                FormParams values;
                values["enabled"]         = form_value(form, "enabled");
                values["webhook_url"]     = form_value(form, "webhook_url");
                values["on_down"]         = form_value(form, "on_down");
                values["on_recovery"]     = form_value(form, "on_recovery");
                values["on_maintenance"]  = form_value(form, "on_maintenance");
                values["timeout_seconds"] = form_value(form, "timeout_seconds");
                values["max_retries"]     = form_value(form, "max_retries");
                values["email.enabled"]   = form_value(form, "email.enabled");
                values["email.starttls"]  = form_value(form, "email.starttls");
                values["email.smtp_url"]  = form_value(form, "email.smtp_url");
                values["email.from"]      = form_value(form, "email.from");
                values["email.to"]        = form_value(form, "email.to");
                values["email.username"]  = form_value(form, "email.username");
                values["email.password"]  = form_value(form, "email.password");

                // Validate using Config::validate_from_form
                auto validation = validate_from_form(values);
                if (!validation.ok) {
                    std::cerr << "DEBUG: alerts validation failed: field=" << validation.error_field
                              << " message=" << validation.error_message << '\n';
                    std::cerr << "DEBUG: values map keys:";
                    for (auto const& [k, v] : values) {
                        std::cerr << " " << k << "=" << v;
                    }
                    std::cerr << '\n';
                    send_html(
                        c,
                        200,
                        render_config_form("alerts", values, validation.error_field, validation.error_message, csrf));
                    return;
                }

                // Build new config from current + form values
                Config new_config = config_;

                // Update alerts section
                new_config.alerts.enabled     = (values["enabled"] == "on" || values["enabled"] == "true");
                std::string const new_webhook = values["webhook_url"];
                if (!new_webhook.empty()) {
                    new_config.alerts.webhook_url = new_webhook;
                }
                new_config.alerts.on_down     = (values["on_down"] == "on" || values["on_down"] == "true");
                new_config.alerts.on_recovery = (values["on_recovery"] == "on" || values["on_recovery"] == "true");
                new_config.alerts.on_maintenance =
                    (values["on_maintenance"] == "on" || values["on_maintenance"] == "true");
                {
                    int const timeout = safe_atoi(values["timeout_seconds"].c_str());
                    if (timeout >= 1 && timeout <= 300) {
                        new_config.alerts.timeout_seconds = timeout;
                    }
                }
                {
                    int const retries = safe_atoi(values["max_retries"].c_str());
                    if (retries >= 0 && retries <= 5) {
                        new_config.alerts.max_retries = retries;
                    }
                }
                new_config.alerts.email.enabled =
                    (values["email.enabled"] == "on" || values["email.enabled"] == "true");
                new_config.alerts.email.starttls =
                    (values["email.starttls"] == "on" || values["email.starttls"] == "true");
                new_config.alerts.email.smtp_url = values["email.smtp_url"];
                new_config.alerts.email.from     = values["email.from"];
                new_config.alerts.email.to       = values["email.to"];
                new_config.alerts.email.username = values["email.username"];
                // Only update password if non-blank (blank = keep current)
                if (!values["email.password"].empty()) {
                    new_config.alerts.email.password = values["email.password"];
                }

                if (write_config_atomic(new_config, "alerts")) {
                    config_ = std::move(new_config);
                    send_reply(c, 303, redirect_headers("/admin/config/alerts"), "See Other");
                } else {
                    send_reply(c, 500, kTextHeaders, "Failed to write config");
                }
                return;
            }

            // POST /admin/config/history - Update history retention config
            if (path == "/admin/config/history" && method == "POST") {
                // CSRF validation (submitted already validated at line 1570)
                if (!constant_time_equals(submitted, csrf)) {
                    send_reply(c, 403, kTextHeaders, "Invalid CSRF token");
                    return;
                }

                // Parse form values
                FormParams values;
                values["check_history_retention_days"] = form_value(form, "check_history_retention_days");
                values["max_check_results"]            = form_value(form, "max_check_results");
                values["cleanup_interval_seconds"]     = form_value(form, "cleanup_interval_seconds");

                // Validate using Config::validate_from_form
                auto validation = validate_from_form(values);
                if (!validation.ok) {
                    send_html(
                        c,
                        200,
                        render_config_form("history", values, validation.error_field, validation.error_message, csrf));
                    return;
                }

                // Build new config from current + form values
                Config new_config = config_;

                // Update history section
                {
                    int const retention = safe_atoi(values["check_history_retention_days"].c_str());
                    if (retention >= 0 && retention <= 36500) {
                        new_config.history.check_history_retention_days = retention;
                    }
                }
                {
                    int const max_results = safe_atoi(values["max_check_results"].c_str());
                    if (max_results >= 0 && max_results <= 100000000) {
                        new_config.history.max_check_results = max_results;
                    }
                }
                {
                    int const cleanup = safe_atoi(values["cleanup_interval_seconds"].c_str());
                    if (cleanup >= 1 && cleanup <= 86400) {
                        new_config.history.cleanup_interval_seconds = cleanup;
                    }
                }

                if (write_config_atomic(new_config, "history")) {
                    config_ = std::move(new_config);
                    send_reply(c, 303, redirect_headers("/admin/config/history"), "See Other");
                } else {
                    send_reply(c, 500, kTextHeaders, "Failed to write config");
                }
                return;
            }

            // POST /admin/config/flap - Update flap detection config
            if (path == "/admin/config/flap" && method == "POST") {
                // CSRF validation (submitted already validated at line 1570)
                if (!constant_time_equals(submitted, csrf)) {
                    send_reply(c, 403, kTextHeaders, "Invalid CSRF token");
                    return;
                }

                // Parse form values
                FormParams values;
                values["enabled"]           = form_value(form, "enabled");
                values["window_seconds"]    = form_value(form, "window_seconds");
                values["start_threshold"]   = form_value(form, "start_threshold");
                values["stability_seconds"] = form_value(form, "stability_seconds");

                std::cerr << "DEBUG flap POST: values:";
                for (auto const& [k, v] : values) {
                    std::cerr << " " << k << "=" << v;
                }
                std::cerr << '\n';

                // Validate using Config::validate_from_form
                auto validation = validate_from_form(values);
                if (!validation.ok) {
                    std::cerr << "DEBUG flap validation failed: field=" << validation.error_field
                              << " message=" << validation.error_message << '\n';
                    send_html(
                        c,
                        200,
                        render_config_form("flap", values, validation.error_field, validation.error_message, csrf));
                    return;
                }

                // Additional validation: window_seconds > stability_seconds
                int const window    = safe_atoi(values["window_seconds"].c_str());
                int const stability = safe_atoi(values["stability_seconds"].c_str());
                if (window <= stability) {
                    send_html(
                        c,
                        200,
                        render_config_form(
                            "flap", values, "window_seconds", "Window must be greater than stability seconds", csrf));
                    return;
                }

                // Build new config from current + form values
                Config new_config = config_;

                // Update flap section
                new_config.flap.enabled = (values["enabled"] == "on" || values["enabled"] == "true");
                if (window >= 1 && window <= 86400) {
                    new_config.flap.window_seconds = window;
                }
                {
                    int const threshold = safe_atoi(values["start_threshold"].c_str());
                    if (threshold >= 2 && threshold <= 16) {
                        new_config.flap.start_threshold = threshold;
                    }
                }
                if (stability >= 1 && stability <= 86400) {
                    new_config.flap.stability_seconds = stability;
                }

                if (write_config_atomic(new_config, "flap")) {
                    config_ = std::move(new_config);
                    send_reply(c, 303, redirect_headers("/admin/config/flap"), "See Other");
                } else {
                    send_reply(c, 500, kTextHeaders, "Failed to write config");
                }
                return;
            }

            // POST /admin/config/web - Update web config
            if (path == "/admin/config/web" && method == "POST") {
                // CSRF already validated at line 1621
                // Parse form values
                FormParams values;
                values["enabled"]         = form_value(form, "enabled");
                values["bind"]            = form_value(form, "bind");
                values["port"]            = form_value(form, "port");
                values["static_dir"]      = form_value(form, "static_dir");
                values["refresh_seconds"] = form_value(form, "refresh_seconds");
                values["secure_cookies"]  = form_value(form, "secure_cookies");
                values["allowed_origin"]  = form_value(form, "allowed_origin");

                // Validate using Config::validate_from_form
                auto validation = validate_from_form(values);
                if (!validation.ok) {
                    send_html(
                        c,
                        200,
                        render_config_form("web", values, validation.error_field, validation.error_message, csrf));
                    return;
                }

                // Build new config from current + form values
                Config new_config = config_;

                // Update web section
                new_config.web.enabled = (values["enabled"] == "on" || values["enabled"] == "true");
                if (!values["bind"].empty()) {
                    new_config.web.bind = values["bind"];
                }
                int const port_val = safe_atoi(values["port"].c_str());
                if (port_val >= 0 && port_val <= 65535) {
                    new_config.web.port = port_val;
                }
                if (!values["static_dir"].empty()) {
                    new_config.web.static_dir = values["static_dir"];
                }
                int const refresh = safe_atoi(values["refresh_seconds"].c_str());
                if (refresh >= 0) {
                    new_config.web.refresh_seconds = refresh;
                }
                new_config.web.secure_cookies =
                    (values["secure_cookies"] == "on" || values["secure_cookies"] == "true");
                if (!values["allowed_origin"].empty()) {
                    new_config.web.allowed_origin = values["allowed_origin"];
                }

                // Track restart-required fields that changed
                std::vector<std::string> restart_fields;
                if (config_.web.bind != new_config.web.bind) {
                    restart_fields.emplace_back("bind");
                }
                if (config_.web.port != new_config.web.port) {
                    restart_fields.emplace_back("port");
                }
                if (config_.web.secure_cookies != new_config.web.secure_cookies) {
                    restart_fields.emplace_back("secure_cookies");
                }

                if (write_config_atomic(new_config, "web", !restart_fields.empty())) {
                    // The session cookie name flips with secure_cookies, so
                    // re-issue it under the new name (and expire the old
                    // one); otherwise enabling the flag silently signs the
                    // admin out.
                    std::string transition_cookies;
                    if (config_.web.secure_cookies != new_config.web.secure_cookies) {
                        std::string ignored_csrf;
                        std::string session_token;
                        if (session_for(hm, ignored_csrf, session_token)) {
                            transition_cookies +=
                                session_cookie_header(new_config.web.secure_cookies, session_token, 1800);
                            transition_cookies += session_cookie_header(config_.web.secure_cookies, "", 0);
                        }
                    }
                    config_ = std::move(new_config);
                    // Redirect with restart banner info in query param
                    if (!restart_fields.empty()) {
                        std::string restart_msg = "Restart required for: ";
                        for (size_t i = 0; i < restart_fields.size(); ++i) {
                            if (i > 0) {
                                restart_msg += ", ";
                            }
                            restart_msg += restart_fields.at(i);
                        }
                        std::string const location = "/admin/config/web?restart=" + urlencode(restart_msg);
                        send_reply(c, 303, redirect_headers(location, transition_cookies), "See Other");
                    } else {
                        send_reply(c, 303, redirect_headers("/admin/config/web", transition_cookies), "See Other");
                    }
                } else {
                    send_reply(c, 500, kTextHeaders, "Failed to write config");
                }
                return;
            }

            // For other config sections, return 404
            send_reply(c, 404, kTextHeaders, "Config section not implemented yet");
            return;
        }

        if (path.starts_with("/admin/users")) {
            if (!constant_time_equals(form_value(form, "csrf"), csrf)) {
                send_reply(c, 403, kTextHeaders, "Invalid CSRF token");
                return;
            }
            if (!require_recent_auth(c, hm, csrf, token, user_id)) {
                return;
            }
            if (path == "/admin/users") {
                if (!auth_->add_user(
                        form_value(form, "username"), form_value(form, "password"), form_value(form, "role"))) {
                    send_html(c, 400, render_users_page(csrf, "Username taken, invalid name/role, or weak password"));
                    return;
                }
                auth_log(
                    "user_admin",
                    "success",
                    username_of(*auth_, user_id),
                    ip,
                    "add_user " + form_value(form, "username"));
                send_reply(c, 303, redirect_headers("/admin/users"), "See Other");
                return;
            }
            int id = 0;
            if (!parse_positive_int(form_value(form, "id"), id)) {
                send_reply(c, 400, kTextHeaders, "Invalid user id");
                return;
            }
            if (path == "/admin/users/role") {
                if (!auth_->set_user_role(id, form_value(form, "role"))) {
                    send_html(c, 400, render_users_page(csrf, "Cannot change that role (last admin?)"));
                    return;
                }
                auth_log(
                    "user_admin",
                    "success",
                    username_of(*auth_, user_id),
                    ip,
                    "set_role id=" + std::to_string(id) + " role=" + form_value(form, "role"));
                send_reply(c, 303, redirect_headers("/admin/users"), "See Other");
                return;
            }
            if (path == "/admin/users/delete") {
                if (!auth_->delete_user(id)) {
                    send_html(c, 400, render_users_page(csrf, "Cannot delete that user (last admin?)"));
                    return;
                }
                auth_log(
                    "user_admin", "success", username_of(*auth_, user_id), ip, "delete_user id=" + std::to_string(id));
                send_reply(c, 303, redirect_headers("/admin/users"), "See Other");
                return;
            }
            if (path == "/admin/users/password") {
                auto const temporary = auth_->reset_user_password(id);
                if (!temporary) {
                    send_reply(c, 404, kTextHeaders, "User not found");
                    return;
                }
                auth_log(
                    "user_admin",
                    "success",
                    username_of(*auth_, user_id),
                    ip,
                    "reset_password id=" + std::to_string(id));
                // Shown once, in the page body: never in a URL or a log.
                send_html(
                    c,
                    200,
                    render_users_page(csrf, {}, "Temporary password: " + *temporary + " (change on next login)"));
                return;
            }
            send_reply(c, 404, kTextHeaders, "Not found");
            return;
        }

        if (path == "/admin/identities") {
            if (!constant_time_equals(form_value(form, "csrf"), csrf)) {
                send_reply(c, 403, kTextHeaders, "Invalid CSRF token");
                return;
            }
            if (!require_recent_auth(c, hm, csrf, token, user_id)) {
                return;
            }
            std::string const identity_key  = form_value(form, "identity_key");
            std::string const identity_type = form_value(form, "type");
            int identity_user_id            = 0;
            if (identity_key.empty() || (identity_type != "oidc" && identity_type != "github") ||
                !parse_positive_int(form_value(form, "user_id"), identity_user_id)) {
                send_reply(c, 400, kTextHeaders, "Invalid identity");
                return;
            }
            if (!auth_->add_identity(identity_user_id, identity_key, identity_type)) {
                send_reply(c, 409, kTextHeaders, "Identity already exists");
                return;
            }
            auth_log(
                "user_admin",
                "success",
                username_of(*auth_, user_id),
                ip,
                "add_identity user_id=" + std::to_string(identity_user_id));
            send_reply(c, 303, redirect_headers("/admin/identities"), "See Other");
            return;
        }

        if (path == "/admin/identities/delete") {
            if (!constant_time_equals(form_value(form, "csrf"), csrf)) {
                send_reply(c, 403, kTextHeaders, "Invalid CSRF token");
                return;
            }
            if (!require_recent_auth(c, hm, csrf, token, user_id)) {
                return;
            }
            int id = 0;
            if (!parse_positive_int(form_value(form, "id"), id)) {
                send_reply(c, 400, kTextHeaders, "Invalid identity id");
                return;
            }
            // The local break-glass identity is refused by AuthManager.
            if (!auth_->remove_identity(id)) {
                send_reply(c, 404, kTextHeaders, "Identity not found or protected");
                return;
            }
            auth_log(
                "user_admin", "success", username_of(*auth_, user_id), ip, "remove_identity id=" + std::to_string(id));
            send_reply(c, 303, redirect_headers("/admin/identities"), "See Other");
            return;
        }

        if (path == "/incident/create") {
            // The create bucket records every attempt, not only failures.
            if (auth_->rate_limited("create", ip)) {
                send_reply(c, 403, kTextHeaders, "Too many create attempts");
                return;
            }
            auth_->record_attempt("create", ip);
            if (!constant_time_equals(form_value(form, "csrf"), csrf)) {
                send_reply(c, 403, kTextHeaders, "Invalid CSRF token");
                return;
            }
            std::string const service_id  = form_value(form, "service_id");
            std::string const status      = form_value(form, "status");
            std::string const description = form_value(form, "description");
            // The partial unique index is the real guard. Checking first
            // keeps a duplicate from depending on SQLite error text.
            auto const open_incidents = incidents_->list(true);
            if (std::ranges::any_of(open_incidents, [&service_id](auto const & open) {
                    return open.service_id == service_id;
                })) {
                send_reply(c, 409, kTextHeaders, "Incident already open");
                return;
            }
            try {
                incidents_->create(service_id, status, description);
            } catch (IncidentError const & error) {
                std::string_view const message(error.what());
                bool const duplicate = message.find("already has an open incident") != std::string_view::npos;
                send_reply(
                    c, duplicate ? 409 : 400, kTextHeaders, duplicate ? "Incident already open" : "Invalid incident");
                return;
            } catch (std::exception const &) {
                send_reply(c, 500, kTextHeaders, "Internal server error");
                return;
            }
            send_reply(c, 200, kTextHeaders, "Incident created");
            return;
        }

        if (path == "/incident/close") {
            // The token is shared with create and password changes, so it
            // must only travel in the POST body: URLs end up in access
            // logs, browser history and Referer headers.
            if (!constant_time_equals(form_value(form, "csrf"), csrf)) {
                send_reply(c, 403, kTextHeaders, "Invalid CSRF token");
                return;
            }
            if (!require_recent_auth(c, hm, csrf, token, user_id)) {
                return;
            }
            std::string_view const query = as_view(hm->query);
            std::string id_text          = query_value(query, "id");
            if (id_text.empty()) {
                id_text = form_value(form, "id"); // hidden field from the dashboard
            }
            int id = 0;
            if (!parse_positive_int(id_text, id)) {
                send_reply(c, 400, kTextHeaders, "Invalid incident id");
                return;
            }
            if (!incidents_->close(id)) {
                send_reply(c, 404, kTextHeaders, "Incident not found");
                return;
            }
            send_reply(c, 200, kTextHeaders, "Incident closed");
            return;
        }

        send_reply(c, 404, kTextHeaders, "Not found");
        return;
    }

    send_reply(c, 404, kTextHeaders, "Not found");
}

void WebServer::dispatch_v1(
    struct mg_connection* c, struct mg_http_message* hm, std::string_view method, std::string_view path)
{
    try {
        // GET /api/v1/status: exact StatusRenderer::render_json schema; anonymous
        // access allowed; a password-change-required admin session is rejected.
        if (path == "/api/v1/status") {
            std::string csrf;
            std::string token;
            int user_id = 0;
            // A password-change-required admin session is rejected; anonymous
            // access stays allowed. Checked before the method check.
            if (session_for(hm, csrf, token, &user_id) && auth_->must_change_password(user_id)) {
                send_reply(
                    c, 403, kJsonHeaders, json_error(403, "password_change_required", "Password change required"));
                return;
            }

            if (method != "GET") {
                // Per-route Allow.
                std::string const headers = std::string(kJsonHeaders) + "Allow: GET\r\n";
                send_reply(c, 405, headers, json_error(405, "method_not_allowed", "Method not allowed"));
                return;
            }

            send_reply(c, 200, kJsonHeaders, renderer_.render_json(storage_));
            return;
        }
        // GET /api/v1/events: SSE endpoint for real-time updates
        if (path == "/api/v1/events" && method == "GET") {
            std::string csrf;
            std::string token;
            int user_id = 0;
            if (!session_for(hm, csrf, token, &user_id)) {
                send_reply(c, 303, redirect_headers("/login"), "See Other");
                return;
            }
            if (auth_->must_change_password(user_id)) {
                send_reply(
                    c, 403, kJsonHeaders, json_error(403, "password_change_required", "Password change required"));
                return;
            }
            // Check per-IP limit via registry
            std::string const ip = remote_ip(c);
            if (!sse_registry_.register_connection(c, ip)) {
                send_reply(c, 503, kTextHeaders, "Too many SSE connections");
                return;
            }
            // SSE is a long-lived streaming response: write the headers by
            // hand (no Content-Length) and keep is_resp set so mongoose neither
            // finalizes the response nor closes the connection.
            std::string const sse_headers =
                "HTTP/1.1 200 OK\r\n"
                "Content-Type: text/event-stream; charset=utf-8\r\n"
                "Cache-Control: no-cache\r\n"
                "Connection: keep-alive\r\n"
                "X-Accel-Buffering: no\r\n" +
                extra_headers_ + "\r\n";
            (void)mg_send(c, sse_headers.data(), sse_headers.size());
            constexpr std::string_view kConnected = ": connected\n\n";
            (void)mg_send(c, kConnected.data(), kConnected.size());
            c->is_resp = 1;
            return;
        }
        // ---- Admin-only v1 incident reads ----
        constexpr std::string_view kIncidentsRoute  = "/api/v1/incidents";
        constexpr std::string_view kIncidentsPrefix = "/api/v1/incidents/";

        // Shared strict query parsing for v1; malformed encoding rejected.
        auto parse_query = [](std::string_view query, FormParams& out) -> bool {
            if (query.starts_with('?')) {
                query.remove_prefix(1);
            }
            return parse_form(query, out) == FormResult::Ok;
        };

        // Shared session+role check for v1 routes; sends the error itself.
        // `csrf_out` receives the session CSRF token for mutation checks.
        auto require_admin = [&](struct mg_connection* conn,
                                 struct mg_http_message* msg,
                                 std::string& csrf_out,
                                 std::string_view minimum = "viewer") -> bool {
            std::string token;
            int user_id = 0;
            std::string role;
            if (!session_for(msg, csrf_out, token, &user_id, &role)) {
                send_reply(conn, 401, kJsonHeaders, json_error(401, "unauthorized", "Authentication required"));
                return false;
            }
            // Password-change-required admins are blocked on v1 reads too;
            // checked before the method check.
            if (auth_->must_change_password(user_id)) {
                send_reply(
                    conn, 403, kJsonHeaders, json_error(403, "password_change_required", "Password change required"));
                return false;
            }
            if (!role_allows(role, minimum)) {
                send_reply(conn, 403, kJsonHeaders, json_error(403, "forbidden", "Insufficient role"));
                return false;
            }
            return true;
        };

        // ---- Admin-only v1 history reads (JSON and CSV) ----
        if (path == "/api/v1/history" || path == "/api/v1/history.csv") {
            std::string session_csrf;
            if (!require_admin(c, hm, session_csrf)) {
                return;
            }
            if (method != "GET") {
                send_reply(c, 405, kJsonHeaders, json_error(405, "method_not_allowed", "Method not allowed"));
                return;
            }
            FormParams params;
            if (!parse_query(as_view(hm->query), params)) {
                send_reply(c, 400, kJsonHeaders, json_error(400, "invalid_query", "Malformed query string"));
                return;
            }
            HistoryQuery filter;
            filter.service_id           = form_value(params, "service_id");
            std::string const from      = form_value(params, "from");
            std::string const to        = form_value(params, "to");
            std::string const limit_str = form_value(params, "limit");
            if ((!from.empty() && !valid_history_timestamp(from)) || (!to.empty() && !valid_history_timestamp(to))) {
                send_reply(
                    c, 400, kJsonHeaders, json_error(400, "invalid_time", "from/to must be YYYY-MM-DDTHH:MM:SSZ"));
                return;
            }
            int limit_value = 100;
            if (!limit_str.empty() && (!parse_positive_int(limit_str, limit_value) || limit_value > 1000)) {
                send_reply(c, 400, kJsonHeaders, json_error(400, "invalid_limit", "limit must be in range 1..1000"));
                return;
            }
            filter.from     = from.empty() ? utc_iso_now(-86400) : from;
            filter.to       = to.empty() ? utc_iso_now(0) : to;
            filter.limit    = limit_value;
            auto const rows = history_rows(filter);

            if (path == "/api/v1/history.csv") {
                std::string csv =
                    "\"service_id\",\"checked_at\",\"success\",\"status\",\"status_code\",\"latency_ms\","
                    "\"error_message\"\n";
                for (auto const & row : rows) {
                    csv += csv_field(row.service_id) + "," + csv_field(row.checked_at) + "," +
                           csv_field(row.success ? "true" : "false") + "," + csv_field(row.status) + "," +
                           csv_field(std::to_string(row.status_code)) + "," +
                           csv_field(std::to_string(row.latency_ms)) + "," + csv_field(row.error_message) + "\n";
                }
                std::string const headers =
                    "Content-Type: text/csv; charset=utf-8\r\n"
                    "X-Content-Type-Options: nosniff\r\n"
                    "Content-Disposition: attachment; filename=\"pinghq-history.csv\"\r\n";
                send_reply(c, 200, headers, csv);
                return;
            }
            std::string body = "[";
            for (std::size_t i = 0; i < rows.size(); ++i) {
                if (i > 0) {
                    body += ", ";
                }
                body += history_row_json(rows.at(i));
            }
            body += "]";
            send_reply(c, 200, kJsonHeaders, body);
            return;
        }

        // GET /api/v1/analytics: incident + check-history KPIs for one window.
        if (path == "/api/v1/analytics") {
            std::string session_csrf;
            if (!require_admin(c, hm, session_csrf)) {
                return;
            }
            if (method != "GET") {
                send_reply(c, 405, kJsonHeaders, json_error(405, "method_not_allowed", "Method not allowed"));
                return;
            }
            FormParams params;
            if (!parse_query(as_view(hm->query), params)) {
                send_reply(c, 400, kJsonHeaders, json_error(400, "invalid_query", "Malformed query string"));
                return;
            }
            AnalyticsWindow window;
            std::string error;
            if (!parse_analytics_window(form_value(params, "from"), form_value(params, "to"), window, error)) {
                send_reply(c, 400, kJsonHeaders, json_error(400, "invalid_window", error));
                return;
            }
            auto const report = compute_analytics(*db_, history_db_ ? &*history_db_ : nullptr, service_pairs(), window);
            send_reply(c, 200, kJsonHeaders, analytics_json(report));
            return;
        }

        // GET /api/v1/incidents (+ POST on this route in a later task)
        if (path == kIncidentsRoute) {
            std::string session_csrf;
            if (!require_admin(c, hm, session_csrf, method == "GET" ? "viewer" : "operator")) {
                return;
            }

            // POST /api/v1/incidents: create an incident (admin + CSRF).
            if (method == "POST") {
                // Order pinned: 401 auth -> must_change_password -> body cap
                // (413) -> content-type (415) -> invalid JSON (400) -> CSRF
                // (403) -> field validation (422).
                std::string_view const body_view = as_view(hm->body);
                if (body_view.size() > kMaxFormBytes) {
                    send_reply(c, 413, kJsonHeaders, json_error(413, "payload_too_large", "Request entity too large"));
                    return;
                }
                if (!v1_json_content_type(hm)) {
                    send_reply(
                        c,
                        415,
                        kJsonHeaders,
                        json_error(415, "unsupported_media_type", "Content-Type must be application/json"));
                    return;
                }

                // invalid/empty JSON -> 400; non-object handled below.
                simdjson::dom::parser json_parser;
                simdjson::dom::element doc;
                std::string const body(body_view);
                if (body_view.empty() || json_parser.parse(body).get(doc) != simdjson::SUCCESS) {
                    send_reply(c, 400, kJsonHeaders, json_error(400, "invalid_json", "Invalid JSON body"));
                    return;
                }

                // CSRF: `csrf` JSON field is a known field, not unknown.
                bool json_csrf_present = false;
                std::string json_csrf;
                bool is_object = false;
                simdjson::dom::object object;
                if (doc.get_object().get(object) == simdjson::SUCCESS) {
                    is_object = true;
                    simdjson::dom::element csrf_element;
                    if (object.at_key("csrf").get(csrf_element) == simdjson::SUCCESS) {
                        json_csrf_present = true;
                        std::string_view csrf_value;
                        if (csrf_element.is_string() &&
                            csrf_element.get_string().get(csrf_value) == simdjson::SUCCESS) {
                            json_csrf = std::string(csrf_value);
                        }
                    }
                }
                if (!resolve_csrf(hm, json_csrf_present, json_csrf, session_csrf)) {
                    send_reply(c, 403, kJsonHeaders, json_error(403, "invalid_csrf", "Invalid CSRF token"));
                    return;
                }

                // JSON body must be an object.
                if (!is_object) {
                    send_reply(c, 422, kJsonHeaders, json_error(422, "invalid_body", "JSON body must be an object"));
                    return;
                }

                // Unknown fields -> 422; `csrf` known; everything else checked.
                bool unknown_field = false;
                for (auto const member : object) {
                    std::string_view const key = member.key;
                    if (key != "service_id" && key != "status" && key != "description" && key != "csrf") {
                        unknown_field = true;
                        break;
                    }
                }
                if (unknown_field) {
                    send_reply(c, 422, kJsonHeaders, json_error(422, "unknown_field", "Unknown field"));
                    return;
                }

                // service_id: required non-empty string naming a configured service.
                simdjson::dom::element service_id_element;
                if (object.at_key("service_id").get(service_id_element) != simdjson::SUCCESS ||
                    !service_id_element.is_string()) {
                    send_reply(c, 422, kJsonHeaders, json_error(422, "invalid_service_id", "service_id required"));
                    return;
                }
                std::string_view service_id_view;
                (void)service_id_element.get_string().get(service_id_view);
                if (service_id_view.empty()) {
                    send_reply(c, 422, kJsonHeaders, json_error(422, "invalid_service_id", "service_id required"));
                    return;
                }
                std::string const service_id(service_id_view);
                auto const & services    = storage_.services_view();
                bool const known_service = std::ranges::any_of(services, [&service_id](auto const & svc) {
                    return svc->id == service_id;
                });
                if (!known_service) {
                    send_reply(c, 422, kJsonHeaders, json_error(422, "unknown_service", "Unknown service_id"));
                    return;
                }

                // status: required `down`|`maintenance`; `closed` -> 422.
                simdjson::dom::element status_element;
                if (object.at_key("status").get(status_element) != simdjson::SUCCESS || !status_element.is_string()) {
                    send_reply(c, 422, kJsonHeaders, json_error(422, "invalid_status", "status required"));
                    return;
                }
                std::string_view status_view;
                (void)status_element.get_string().get(status_view);
                if (status_view != "down" && status_view != "maintenance") {
                    send_reply(
                        c, 422, kJsonHeaders, json_error(422, "invalid_status", "status must be down|maintenance"));
                    return;
                }
                std::string const status(status_view);

                // description: optional string; trimmed; <=2000 (IncidentManager).
                std::string description;
                simdjson::dom::element description_element;
                if (object.at_key("description").get(description_element) == simdjson::SUCCESS) {
                    if (!description_element.is_string()) {
                        send_reply(
                            c,
                            422,
                            kJsonHeaders,
                            json_error(422, "invalid_description", "description must be a string"));
                        return;
                    }
                    std::string_view description_view;
                    (void)description_element.get_string().get(description_view);
                    description = std::string(description_view);
                }

                // One open incident per service. IncidentManager::create
                // validates field order (trim/<=2000 before duplicate) and the
                // partial unique index is the real guard; classify its error.
                int id = 0;
                try {
                    id = incidents_->create(service_id, status, description);
                } catch (IncidentError const & error) {
                    // Map IncidentError; never leak internals. Duplicate -> 409.
                    bool const duplicate =
                        std::string_view(error.what()).find("already has an open incident") != std::string_view::npos;
                    send_reply(
                        c,
                        duplicate ? 409 : 422,
                        kJsonHeaders,
                        json_error(
                            duplicate ? 409 : 422,
                            duplicate ? "incident_already_open" : "invalid_incident",
                            duplicate ? "Incident already open" : "Invalid incident"));
                    return;
                } catch (std::exception const &) {
                    send_reply(c, 500, kJsonHeaders, json_error(500, "internal_server_error", "Internal server error"));
                    return;
                }

                // Read back the created incident; 201 + Location.
                auto const created = incidents_->get(id);
                if (!created.has_value()) {
                    send_reply(c, 500, kJsonHeaders, json_error(500, "internal_server_error", "Internal server error"));
                    return;
                }
                std::string const location = "/api/v1/incidents/" + std::to_string(id);
                std::string const headers  = std::string(kJsonHeaders) + "Location: " + location + "\r\n";
                send_reply(c, 201, headers, incident_json(*created));
                return;
            }

            if (method != "GET") {
                std::string const headers = std::string(kJsonHeaders) + "Allow: GET, POST\r\n";
                send_reply(c, 405, headers, json_error(405, "method_not_allowed", "Method not allowed"));
                return;
            }

            FormParams params;
            if (!parse_query(as_view(hm->query), params)) {
                send_reply(c, 400, kJsonHeaders, json_error(400, "invalid_query", "Malformed query string"));
                return;
            }
            bool const has_unknown_param = std::ranges::any_of(params, [](auto const & entry) {
                return entry.first != "status" && entry.first != "service_id";
            });
            if (has_unknown_param) {
                send_reply(c, 400, kJsonHeaders, json_error(400, "unknown_query_param", "Unknown query parameter"));
                return;
            }

            std::string status = "all";
            if (auto const it = params.find("status"); it != params.end()) {
                status = it->second;
            }
            if (status != "all" && status != "open" && status != "closed") {
                send_reply(c, 400, kJsonHeaders, json_error(400, "invalid_status", "Invalid status filter"));
                return;
            }

            // open -> list(true); closed/all -> list(false) then filter.
            bool const open_only   = status == "open";
            bool const closed_only = status == "closed";

            std::string service_id_filter;
            bool has_service_filter = false;
            if (auto const it = params.find("service_id"); it != params.end()) {
                service_id_filter  = it->second;
                has_service_filter = true;
            }

            std::vector<IncidentSnapshot> selected;
            for (auto const & incident : incidents_->list(open_only)) {
                if (closed_only && incident.closed_at.empty()) {
                    continue;
                }
                if (has_service_filter && incident.service_id != service_id_filter) {
                    continue;
                }
                selected.push_back(incident);
            }
            send_reply(c, 200, kJsonHeaders, incidents_json(selected));
            return;
        }

        // GET /api/v1/incidents/{id} (+ PATCH on this route in a later task)
        if (path.starts_with(kIncidentsPrefix)) {
            std::string_view const rest = path.substr(kIncidentsPrefix.size());
            // {id} is a single path component; empty/trailing slash/extra -> 404.
            if (rest.empty() || rest.find('/') != std::string_view::npos) {
                send_reply(c, 404, kJsonHeaders, json_error(404, "not_found", "Not found"));
                return;
            }

            std::string session_csrf;
            if (!require_admin(c, hm, session_csrf, method == "GET" ? "viewer" : "operator")) {
                return;
            }

            // PATCH /api/v1/incidents/{id}: update description and/or close.
            if (method == "PATCH") {
                // No query parameters are defined on the item route.
                FormParams patch_query;
                if (!parse_query(as_view(hm->query), patch_query)) {
                    send_reply(c, 400, kJsonHeaders, json_error(400, "invalid_query", "Malformed query string"));
                    return;
                }
                if (!patch_query.empty()) {
                    send_reply(c, 400, kJsonHeaders, json_error(400, "unknown_query_param", "Unknown query parameter"));
                    return;
                }

                // Non-integer / non-positive id -> 404 (not 400).
                int patch_id = 0;
                if (!parse_positive_int(rest, patch_id)) {
                    send_reply(c, 404, kJsonHeaders, json_error(404, "not_found", "Not found"));
                    return;
                }
                // Unknown id -> 404 (even if the body is invalid; checked first).
                if (!incidents_->get(patch_id).has_value()) {
                    send_reply(c, 404, kJsonHeaders, json_error(404, "not_found", "Not found"));
                    return;
                }

                // Order pinned (as POST): body cap (413) -> content-type (415)
                // -> invalid JSON (400) -> CSRF (403) -> field validation (422).
                std::string_view const body_view = as_view(hm->body);
                if (body_view.size() > kMaxFormBytes) {
                    send_reply(c, 413, kJsonHeaders, json_error(413, "payload_too_large", "Request entity too large"));
                    return;
                }
                if (!v1_json_content_type(hm)) {
                    send_reply(
                        c,
                        415,
                        kJsonHeaders,
                        json_error(415, "unsupported_media_type", "Content-Type must be application/json"));
                    return;
                }

                simdjson::dom::parser json_parser;
                simdjson::dom::element doc;
                std::string const body(body_view);
                if (body_view.empty() || json_parser.parse(body).get(doc) != simdjson::SUCCESS) {
                    send_reply(c, 400, kJsonHeaders, json_error(400, "invalid_json", "Invalid JSON body"));
                    return;
                }

                // CSRF dual source; `csrf` JSON field is known, not unknown.
                bool json_csrf_present = false;
                std::string json_csrf;
                bool is_object = false;
                simdjson::dom::object object;
                if (doc.get_object().get(object) == simdjson::SUCCESS) {
                    is_object = true;
                    simdjson::dom::element csrf_element;
                    if (object.at_key("csrf").get(csrf_element) == simdjson::SUCCESS) {
                        json_csrf_present = true;
                        std::string_view csrf_value;
                        if (csrf_element.is_string() &&
                            csrf_element.get_string().get(csrf_value) == simdjson::SUCCESS) {
                            json_csrf = std::string(csrf_value);
                        }
                    }
                }
                if (!resolve_csrf(hm, json_csrf_present, json_csrf, session_csrf)) {
                    send_reply(c, 403, kJsonHeaders, json_error(403, "invalid_csrf", "Invalid CSRF token"));
                    return;
                }

                // JSON body must be an object.
                if (!is_object) {
                    send_reply(c, 422, kJsonHeaders, json_error(422, "invalid_body", "JSON body must be an object"));
                    return;
                }

                // Unknown fields -> 422; only description/status/csrf known.
                bool unknown_field = false;
                for (auto const member : object) {
                    std::string_view const key = member.key;
                    if (key != "description" && key != "status" && key != "csrf") {
                        unknown_field = true;
                        break;
                    }
                }
                if (unknown_field) {
                    send_reply(c, 422, kJsonHeaders, json_error(422, "unknown_field", "Unknown field"));
                    return;
                }

                // ---- Validate everything before mutating ----
                // description: optional string; trimmed; <=2000.
                constexpr std::size_t kMaxPatchDescriptionLength = 2000;
                bool has_description                             = false;
                std::string description;
                simdjson::dom::element description_element;
                if (object.at_key("description").get(description_element) == simdjson::SUCCESS) {
                    if (!description_element.is_string()) {
                        send_reply(
                            c,
                            422,
                            kJsonHeaders,
                            json_error(422, "invalid_description", "description must be a string"));
                        return;
                    }
                    std::string_view description_view;
                    (void)description_element.get_string().get(description_view);
                    description = std::string(description_view);
                    if (trim_full_ws(description).size() > kMaxPatchDescriptionLength) {
                        send_reply(
                            c,
                            422,
                            kJsonHeaders,
                            json_error(422, "invalid_description", "description exceeds 2000 characters"));
                        return;
                    }
                    has_description = true;
                }

                // status: only `"closed"` accepted; no reopening, no severity change.
                bool close_requested = false;
                simdjson::dom::element status_element;
                if (object.at_key("status").get(status_element) == simdjson::SUCCESS) {
                    if (!status_element.is_string()) {
                        send_reply(c, 422, kJsonHeaders, json_error(422, "invalid_status", "status must be a string"));
                        return;
                    }
                    std::string_view status_view;
                    (void)status_element.get_string().get(status_view);
                    if (status_view != "closed") {
                        send_reply(
                            c, 422, kJsonHeaders, json_error(422, "invalid_status", "status only supports \"closed\""));
                        return;
                    }
                    close_requested = true;
                }

                // Closing is sensitive whichever route asks for it: the JSON
                // API answers with the v1 error envelope instead of the HTML
                // re-verify form.
                if (close_requested) {
                    std::string reverify_csrf;
                    std::string reverify_token;
                    int reverify_user = 0;
                    (void)session_for(hm, reverify_csrf, reverify_token, &reverify_user);
                    if (!auth_->recently_reverified(reverify_token)) {
                        send_reply(
                            c,
                            403,
                            kJsonHeaders,
                            json_error(403, "step_up_required", "Re-verify your password at /admin/reverify"));
                        return;
                    }
                }

                // ---- Apply: description first, then close ----
                if (has_description) {
                    try {
                        (void)incidents_->update(patch_id, description);
                    } catch (IncidentError const &) {
                        send_reply(c, 422, kJsonHeaders, json_error(422, "invalid_description", "Invalid description"));
                        return;
                    }
                }
                if (close_requested) {
                    // close() returns false on already-closed/unknown; not an
                    // error. Repeated close is idempotent 200, no duplicate events.
                    (void)incidents_->close(patch_id);
                }

                // 200 + updated incident (read back get).
                auto const updated = incidents_->get(patch_id);
                if (!updated.has_value()) {
                    send_reply(c, 500, kJsonHeaders, json_error(500, "internal_server_error", "Internal server error"));
                    return;
                }
                send_reply(c, 200, kJsonHeaders, incident_json(*updated));
                return;
            }

            if (method != "GET") {
                std::string const headers = std::string(kJsonHeaders) + "Allow: GET, PATCH\r\n";
                send_reply(c, 405, headers, json_error(405, "method_not_allowed", "Method not allowed"));
                return;
            }

            // No query parameters are defined on the item route.
            FormParams params;
            if (!parse_query(as_view(hm->query), params)) {
                send_reply(c, 400, kJsonHeaders, json_error(400, "invalid_query", "Malformed query string"));
                return;
            }
            if (!params.empty()) {
                send_reply(c, 400, kJsonHeaders, json_error(400, "unknown_query_param", "Unknown query parameter"));
                return;
            }

            // Non-integer / non-positive id -> 404 (not 400).
            int id = 0;
            if (!parse_positive_int(rest, id)) {
                send_reply(c, 404, kJsonHeaders, json_error(404, "not_found", "Not found"));
                return;
            }

            auto const incident = incidents_->get(id);
            if (!incident.has_value()) {
                send_reply(c, 404, kJsonHeaders, json_error(404, "not_found", "Not found"));
                return;
            }
            send_reply(c, 200, kJsonHeaders, incident_json(*incident));
            return;
        }

        // Unknown v1 route: JSON 404, never the legacy text 404.
        send_reply(c, 404, kJsonHeaders, json_error(404, "not_found", "Not found"));
    } catch (std::exception const & error) {
        // Every v1 error is a JSON object; never leak internals. Legacy
        // routing keeps handle_request's plain-text 500. The detail is logged
        // for the operator only.
        std::cerr << "pinghq: v1 request failed: " << sanitize_log_field(error.what()) << '\n';
        send_reply(c, 500, kJsonHeaders, json_error(500, "internal_server_error", "Internal server error"));
    } catch (...) {
        send_reply(c, 500, kJsonHeaders, json_error(500, "internal_server_error", "Internal server error"));
    }
}
