// Copyright 2026 Jens A. Koch.
// SPDX-License-Identifier: MIT
// This file is part of jakoch/pinghq.

#include "AlertTransport.h"

#include <algorithm>
#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <curl/curl.h>
#include <optional>
#include <string>
#include <string_view>

namespace
{

    // libcurl's C API passes numeric options and results as `long`.
    using CurlLong = long; // NOLINT(runtime/int)

    // libcurl's global state is initialized exactly once per process. Cleanup at
    // exit is optional for libcurl. Clang rejects exit-time destructors
    // (-Wexit-time-destructors), so there the static is never destroyed; on the
    // other compilers it is destroyed at exit and runs curl_global_cleanup.
    struct CurlGlobal
    {
            CurlGlobal()
            {
                (void)curl_global_init(CURL_GLOBAL_DEFAULT);
            }

            ~CurlGlobal()
            {
                curl_global_cleanup();
            }

            CurlGlobal(CurlGlobal const &)            = delete;
            CurlGlobal& operator=(CurlGlobal const &) = delete;
            CurlGlobal(CurlGlobal&&)                  = delete;
            CurlGlobal& operator=(CurlGlobal&&)       = delete;
    };

    void ensure_curl_global()
    {
#ifdef __clang__
        [[clang::no_destroy]]
#endif
        static CurlGlobal const global;
        (void)global;
    }

    // Owns one easy handle; curl_easy_cleanup runs exactly once.
    class CurlEasyHandle
    {
        public:
            CurlEasyHandle() : handle_(curl_easy_init())
            {
            }
            ~CurlEasyHandle()
            {
                if (handle_ != nullptr) {
                    curl_easy_cleanup(handle_);
                }
            }

            CurlEasyHandle(CurlEasyHandle const &)            = delete;
            CurlEasyHandle& operator=(CurlEasyHandle const &) = delete;
            CurlEasyHandle(CurlEasyHandle&&)                  = delete;
            CurlEasyHandle& operator=(CurlEasyHandle&&)       = delete;

            [[nodiscard]] CURL* get() const
            {
                return handle_;
            }

        private:
            CURL* handle_ = nullptr;
    };

    // Owns a curl_slist; the linked list is freed exactly once.
    class CurlSlist
    {
        public:
            CurlSlist() = default;
            ~CurlSlist()
            {
                if (list_ != nullptr) {
                    curl_slist_free_all(list_);
                }
            }

            CurlSlist(CurlSlist const &)            = delete;
            CurlSlist& operator=(CurlSlist const &) = delete;
            CurlSlist(CurlSlist&&)                  = delete;
            CurlSlist& operator=(CurlSlist&&)       = delete;

            bool append(std::string const & value)
            {
                curl_slist* const next = curl_slist_append(list_, value.c_str());
                if (next == nullptr) {
                    return false;
                }
                list_ = next;
                return true;
            }

            [[nodiscard]] curl_slist* get() const
            {
                return list_;
            }

        private:
            curl_slist* list_ = nullptr;
    };

    // The webhook response body carries nothing the caller needs; discard it
    // instead of letting libcurl print it to stdout.
    std::size_t discard_body(char* data, std::size_t const size, std::size_t const nmemb, void* userdata)
    {
        (void)data;
        (void)userdata;
        return size * nmemb;
    }

    std::string env_or_empty(char const * const name)
    {
        char const * const value = std::getenv(name);
        return value != nullptr ? std::string(value) : std::string{};
    }

    DeliveryResult option_error(char const * const context, CURLoption const option)
    {
        return {false, std::string(context) + " (option " + std::to_string(static_cast<CurlLong>(option)) + ")"};
    }

    DeliveryResult post_json(std::string const & url, std::string const & payload, int const timeout_seconds)
    {
        ensure_curl_global();
        CurlEasyHandle handle;
        if (handle.get() == nullptr) {
            return {false, "could not create a curl handle"};
        }
        CURL* const easy = handle.get();

        CurlSlist headers;
        if (!headers.append("Content-Type: application/json")) {
            return {false, "could not allocate the request headers"};
        }

        auto const set = [easy](CURLoption option, auto const value) {
            return curl_easy_setopt(easy, option, value) == CURLE_OK;
        };
        // POSTFIELDS keeps a pointer only; payload outlives the transfer.
        if (!set(CURLOPT_URL, url.c_str()) || !set(CURLOPT_POST, CurlLong{1}) ||
            !set(CURLOPT_POSTFIELDS, payload.data()) ||
            !set(CURLOPT_POSTFIELDSIZE, static_cast<CurlLong>(payload.size())) ||
            !set(CURLOPT_HTTPHEADER, headers.get()) ||
            !set(CURLOPT_WRITEFUNCTION, static_cast<curl_write_callback>(&discard_body)) ||
            !set(CURLOPT_TIMEOUT, static_cast<CurlLong>(timeout_seconds)) || !set(CURLOPT_NOSIGNAL, CurlLong{1}) ||
            !set(CURLOPT_FOLLOWLOCATION, CurlLong{0}) || !set(CURLOPT_PROTOCOLS_STR, "http,https")) {
            return {false, "could not configure the request"};
        }
        std::optional<std::string> const ca_bundle = ca_bundle_from_env(env_or_empty("SSL_CERT_FILE"));
        if (ca_bundle && !set(CURLOPT_CAINFO, ca_bundle->c_str())) {
            return {false, "could not configure the CA bundle"};
        }

        CURLcode const code = curl_easy_perform(easy);
        if (code != CURLE_OK) {
            return {false, curl_easy_strerror(code)};
        }

        CurlLong status = 0;
        if (curl_easy_getinfo(easy, CURLINFO_RESPONSE_CODE, &status) != CURLE_OK) {
            return {false, "could not read the HTTP status"};
        }
        if (status < 200 || status >= 300) {
            return {false, "HTTP status " + std::to_string(status)};
        }
        return {true, {}};
    }

    // Upload cursor for the in-memory mail body: libcurl calls the read callback
    // repeatedly and each call continues where the previous one stopped.
    struct MailReader
    {
            std::string_view remaining;
    };

    std::size_t read_mail(char* buffer, std::size_t const size, std::size_t const nmemb, void* userdata)
    {
        auto& reader            = *static_cast<MailReader*>(userdata);
        std::size_t const count = std::min(size * nmemb, reader.remaining.size());
        if (count > 0) {
            std::memcpy(buffer, reader.remaining.data(), count);
            reader.remaining.remove_prefix(count);
        }
        return count;
    }

    DeliveryResult send_mail(EmailConfig const & email, std::string const & mail, int const timeout_seconds)
    {
        ensure_curl_global();
        CurlEasyHandle handle;
        if (handle.get() == nullptr) {
            return {false, "could not create a curl handle"};
        }
        CURL* const easy = handle.get();

        // libcurl keeps pointers only; these strings must outlive the transfer.
        std::string const from = "<" + email.from + ">";
        CurlSlist recipients;
        if (!recipients.append("<" + email.to + ">")) {
            return {false, "could not allocate the mail recipient"};
        }
        MailReader reader{mail};
        std::optional<std::string> const ca_bundle = ca_bundle_from_env(env_or_empty("SSL_CERT_FILE"));

        CURLoption failed_option = CURLOPT_URL;
        auto const set           = [easy, &failed_option](CURLoption option, auto const value) {
            if (curl_easy_setopt(easy, option, value) == CURLE_OK) {
                return true;
            }
            failed_option = option;
            return false;
        };
        bool const require_tls = smtp_tls_mode(email.smtp_url, email.starttls) == TlsMode::Require;
        if (!set(CURLOPT_URL, email.smtp_url.c_str()) || !set(CURLOPT_MAIL_FROM, from.c_str()) ||
            !set(CURLOPT_MAIL_RCPT, recipients.get()) || !set(CURLOPT_UPLOAD, CurlLong{1}) ||
            !set(CURLOPT_READFUNCTION, static_cast<curl_read_callback>(&read_mail)) ||
            !set(CURLOPT_READDATA, &reader) || !set(CURLOPT_INFILESIZE_LARGE, static_cast<curl_off_t>(mail.size())) ||
            !set(CURLOPT_USE_SSL, static_cast<CurlLong>(require_tls ? CURLUSESSL_ALL : CURLUSESSL_NONE)) ||
            !set(CURLOPT_TIMEOUT, static_cast<CurlLong>(timeout_seconds)) || !set(CURLOPT_NOSIGNAL, CurlLong{1}) ||
            !set(CURLOPT_PROTOCOLS_STR, "smtp,smtps")) {
            return option_error("could not configure the mail transfer", failed_option);
        }
        if (ca_bundle && !set(CURLOPT_CAINFO, ca_bundle->c_str())) {
            return option_error("could not configure the CA bundle", failed_option);
        }
        if (!email.username.empty()) {
            if (!set(CURLOPT_USERNAME, email.username.c_str()) || !set(CURLOPT_PASSWORD, email.password.c_str())) {
                return option_error("could not configure the mail credentials", failed_option);
            }
        }

        CURLcode const code = curl_easy_perform(easy);
        if (code != CURLE_OK) {
            return {false, curl_easy_strerror(code)};
        }
        return {true, {}};
    }

} // namespace

TlsMode smtp_tls_mode(std::string const & smtp_url, bool const starttls)
{
    if (smtp_url.starts_with("smtps://")) {
        return TlsMode::Require; // implicit TLS
    }
    if (starttls && smtp_url.starts_with("smtp://")) {
        return TlsMode::Require; // STARTTLS required
    }
    return TlsMode::None;
}

std::optional<std::string> ca_bundle_from_env(std::string const & ssl_cert_file)
{
    if (ssl_cert_file.empty()) {
        return std::nullopt;
    }
    return ssl_cert_file;
}

AlertTransport AlertTransport::native()
{
    return {
        [](std::string const & url, std::string const & payload, int const timeout_seconds) {
            return post_json(url, payload, timeout_seconds);
        },
        [](EmailConfig const & email, std::string const & mail, int const timeout_seconds) {
            return send_mail(email, mail, timeout_seconds);
        }};
}
