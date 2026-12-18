// Copyright 2026 Jens A. Koch.
// SPDX-License-Identifier: MIT
// This file is part of jakoch/pinghq.

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <algorithm>
#include <chrono>
#include <iostream>
#include <limits>
#include <mutex>
#include <sstream>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "core/alert/AlertManager.h"
#include "core/alert/AlertTransport.h"
#include "core/config/Config.h"
#include "test_util.h"

namespace
{

    constexpr auto kWaitTimeout = std::chrono::seconds(3);

    // Records what AlertManager hands to the transport. The worker thread calls
    // the transport while the test thread reads the recorded calls, so every
    // access is serialized by the mutex.
    struct FakeTransport
    {
            std::vector<std::string> webhook_urls;
            std::vector<std::string> webhook_payloads;
            std::vector<EmailConfig> email_accounts;
            std::vector<std::string> mails;
            std::vector<int> attempt_timeouts;
            bool fail_webhook = false;
            bool fail_email   = false;

            AlertTransport transport()
            {
                return {
                    [this](std::string const & url, std::string const & payload, int const timeout_seconds) {
                        std::scoped_lock const lock(mutex);
                        webhook_urls.push_back(url);
                        webhook_payloads.push_back(payload);
                        attempt_timeouts.push_back(timeout_seconds);
                        return DeliveryResult{!fail_webhook, fail_webhook ? "webhook failed" : ""};
                    },
                    [this](EmailConfig const & email, std::string const & mail, int const timeout_seconds) {
                        std::scoped_lock const lock(mutex);
                        email_accounts.push_back(email);
                        mails.push_back(mail);
                        attempt_timeouts.push_back(timeout_seconds);
                        return DeliveryResult{!fail_email, fail_email ? "email failed" : ""};
                    }};
            }

            std::size_t webhook_attempts()
            {
                std::scoped_lock const lock(mutex);
                return webhook_urls.size();
            }

            std::vector<EmailConfig> accounts()
            {
                std::scoped_lock const lock(mutex);
                return email_accounts;
            }

            std::vector<std::string> sent_mails()
            {
                std::scoped_lock const lock(mutex);
                return mails;
            }

            std::size_t attempts()
            {
                std::scoped_lock const lock(mutex);
                return attempt_timeouts.size();
            }

            std::vector<std::string> urls()
            {
                std::scoped_lock const lock(mutex);
                return webhook_urls;
            }

            std::vector<std::string> payloads()
            {
                std::scoped_lock const lock(mutex);
                return webhook_payloads;
            }

            std::vector<int> timeouts()
            {
                std::scoped_lock const lock(mutex);
                return attempt_timeouts;
            }

            bool wait_for_webhooks(std::size_t const minimum)
            {
                auto const deadline = std::chrono::steady_clock::now() + kWaitTimeout;
                while (std::chrono::steady_clock::now() < deadline) {
                    if (webhook_attempts() >= minimum) {
                        return true;
                    }
                    std::this_thread::sleep_for(std::chrono::milliseconds(10));
                }
                return false;
            }

            bool wait_for_attempts(std::size_t const minimum)
            {
                auto const deadline = std::chrono::steady_clock::now() + kWaitTimeout;
                while (std::chrono::steady_clock::now() < deadline) {
                    if (attempts() >= minimum) {
                        return true;
                    }
                    std::this_thread::sleep_for(std::chrono::milliseconds(10));
                }
                return false;
            }

        private:
            std::mutex mutex;
    };

} // namespace

TEST_CASE("smtp TLS mode mirrors the curl flags")
{
    CHECK((smtp_tls_mode("smtps://mail.example.com:465", false)) == (TlsMode::Require));
    CHECK((smtp_tls_mode("smtps://mail.example.com:465", true)) == (TlsMode::Require));
    CHECK((smtp_tls_mode("smtp://mail.example.com:587", true)) == (TlsMode::Require));
    CHECK((smtp_tls_mode("smtp://mail.example.com:25", false)) == (TlsMode::None));
}

TEST_CASE("CA bundle is taken from SSL_CERT_FILE when set")
{
    SECTION("unset or empty")
    {
        CHECK(!ca_bundle_from_env("").has_value());
    }
    SECTION("set")
    {
        auto const bundle = ca_bundle_from_env("/etc/ssl/certs/ca-certificates.crt");
        REQUIRE(bundle.has_value());
        CHECK((*bundle) == ("/etc/ssl/certs/ca-certificates.crt"));
    }
}

namespace
{

    // Redirect stderr while enqueues run so the overflow warning can be asserted.
    class ScopedCerrCapture
    {
        public:
            ScopedCerrCapture() : original_(std::cerr.rdbuf(buffer_.rdbuf()))
            {
            }
            ~ScopedCerrCapture()
            {
                std::cerr.rdbuf(original_);
            }

            ScopedCerrCapture(ScopedCerrCapture const &)            = delete;
            ScopedCerrCapture& operator=(ScopedCerrCapture const &) = delete;

            std::string str() const
            {
                return buffer_.str();
            }

        private:
            std::ostringstream buffer_;
            std::streambuf* original_ = nullptr;
    };

    AlertConfig test_config()
    {
        AlertConfig cfg;
        cfg.enabled         = true;
        cfg.webhook_url     = "https://hooks.example.com/x";
        cfg.timeout_seconds = 1;
        cfg.max_retries     = 2;
        return cfg;
    }

    AlertConfig email_config()
    {
        AlertConfig cfg = test_config();
        cfg.webhook_url.clear();
        cfg.email.enabled  = true;
        cfg.email.smtp_url = "smtp://127.0.0.1:2525";
        cfg.email.from     = "pinghq@example.com";
        cfg.email.to       = "ops@example.com";
        cfg.email.username = "u";
        cfg.email.password = "s3cr3t-pass";
        return cfg;
    }

    bool is_valid_utf8(std::string_view const text)
    {
        std::size_t i = 0;
        while (i < text.size()) {
            auto const lead = static_cast<unsigned char>(text[i]);
            if (lead < 0x80) {
                ++i;
                continue;
            }
            std::size_t continuations = 0;
            if (lead >= 0xC2 && lead <= 0xDF) {
                continuations = 1;
            } else if (lead >= 0xE0 && lead <= 0xEF) {
                continuations = 2;
            } else if (lead >= 0xF0 && lead <= 0xF4) {
                continuations = 3;
            } else {
                return false;
            }
            if (text.size() - i <= continuations) {
                return false;
            }
            for (std::size_t j = 1; j <= continuations; ++j) {
                if ((static_cast<unsigned char>(text[i + j]) & 0xC0) != 0x80) {
                    return false;
                }
            }
            i += continuations + 1;
        }
        return true;
    }

} // namespace

TEST_CASE("alert manager drains on stop")
{
    auto dir       = unique_temp_dir();
    auto const cfg = test_config();
    FakeTransport fake;
    AlertManager manager(cfg, dir, fake.transport());
    manager.start();
    for (int i = 0; i < 3; ++i) {
        manager.enqueue(AlertEvent{"s" + std::to_string(i), "S", "up", "down", "err", 1.5, "2026-11-29T00:00:00Z"});
    }
    manager.stop();

    CHECK((fake.webhook_attempts()) == (3));
    CHECK((fake.urls().front()) == ("https://hooks.example.com/x"));
    for (auto const & payload : fake.payloads()) {
        CHECK(payload.find("\"current_state\": \"down\"") != std::string::npos);
    }
    for (int const timeout : fake.timeouts()) {
        CHECK((timeout) == (cfg.timeout_seconds));
    }
}

TEST_CASE("alert manager delivers an escaped payload")
{
    auto dir = unique_temp_dir();
    FakeTransport fake;
    AlertManager manager(test_config(), dir, fake.transport());
    manager.start();
    manager.enqueue(AlertEvent{"s\"1", "S\\Name", "up", "down", "err\nline", 12.25, "2026-11-29T00:00:00Z"});
    manager.stop();

    REQUIRE((fake.payloads().size()) == (1));
    auto const payload = fake.payloads().front();
    CHECK(payload.find("\"service_id\": \"s\\\"1\"") != std::string::npos);
    CHECK(payload.find("\"service_name\": \"S\\\\Name\"") != std::string::npos);
    CHECK(payload.find("\"previous_state\": \"up\"") != std::string::npos);
    CHECK(payload.find("\"error_message\": \"err\\nline\"") != std::string::npos);
    CHECK(payload.find("\"latency_ms\": 12.25") != std::string::npos);
    CHECK(payload.find("\"timestamp\": \"2026-11-29T00:00:00Z\"") != std::string::npos);
    CHECK(payload.find('\n') == std::string::npos);
}

TEST_CASE("alert manager drops the newest event when the queue is full")
{
    auto dir = unique_temp_dir();
    FakeTransport fake;
    AlertManager manager(test_config(), dir, fake.transport());
    std::string warning;
    {
        ScopedCerrCapture capture;
        // No worker is running yet, so all 129 events stay in the queue.
        for (int i = 0; i < 129; ++i) {
            manager.enqueue(AlertEvent{"s" + std::to_string(i), "S", "up", "down", "err", 1.5, "2026-11-29T00:00:00Z"});
        }
        warning = capture.str();
    }
    CHECK(warning.find("queue full") != std::string::npos);
    CHECK(warning.find("service s128\n") != std::string::npos);
    CHECK((std::count(warning.begin(), warning.end(), '\n')) == (1));

    manager.start();
    manager.stop();

    CHECK((fake.webhook_attempts()) == (128));
    // FIFO order: the last delivered event is s127, not the dropped s128.
    CHECK(fake.payloads().back().find("\"service_id\": \"s127\"") != std::string::npos);
}

TEST_CASE("alert manager performs exactly one attempt plus max_retries")
{
    auto dir = unique_temp_dir();
    FakeTransport fake;
    fake.fail_webhook = true;

    int const max_retries = 2;
    auto cfg              = test_config();
    cfg.max_retries       = max_retries;
    AlertManager manager(cfg, dir, fake.transport());
    manager.start();
    manager.enqueue(AlertEvent{"s0", "S", "up", "down", "err", 1.5, "2026-11-29T00:00:00Z"});
    REQUIRE(fake.wait_for_webhooks(static_cast<std::size_t>(1 + max_retries)));

    // Give the worker time to finish the last attempt before stopping; no extra
    // attempts may appear after stop() either.
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    manager.stop();

    CHECK((fake.webhook_attempts()) == (static_cast<std::size_t>(1 + max_retries)));
}

TEST_CASE("alert manager makes no retries when max_retries is zero")
{
    auto dir = unique_temp_dir();
    FakeTransport fake;
    fake.fail_webhook = true;

    auto cfg        = test_config();
    cfg.max_retries = 0;
    AlertManager manager(cfg, dir, fake.transport());
    manager.start();
    manager.enqueue(AlertEvent{"s0", "S", "up", "down", "err", 1.5, "2026-11-29T00:00:00Z"});
    REQUIRE(fake.wait_for_webhooks(1));
    // Wait past the 1 s retry delay: a regression that scheduled a retry anyway
    // would show up as a second attempt before stop().
    std::this_thread::sleep_for(std::chrono::milliseconds(1200));
    manager.stop();

    CHECK((fake.webhook_attempts()) == (1));
}

TEST_CASE("alert manager passes the webhook URL verbatim")
{
    auto dir = unique_temp_dir();
    FakeTransport fake;

    auto cfg        = test_config();
    cfg.webhook_url = "https://hooks.example.com/x?a=1&b=2";
    AlertManager manager(cfg, dir, fake.transport());
    manager.start();
    manager.enqueue(AlertEvent{"s0", "S", "up", "down", "err", 1.5, "2026-11-29T00:00:00Z"});
    manager.stop();

    REQUIRE((fake.urls().size()) == (1));
    CHECK((fake.urls()[0]) == ("https://hooks.example.com/x?a=1&b=2"));
}

TEST_CASE("alert manager stop interrupts a pending retry wait")
{
    auto dir = unique_temp_dir();
    FakeTransport fake;
    fake.fail_webhook = true;

    auto cfg        = test_config();
    cfg.max_retries = 5;
    AlertManager manager(cfg, dir, fake.transport());
    manager.start();
    manager.enqueue(AlertEvent{"s0", "S", "up", "down", "err", 1.5, "2026-11-29T00:00:00Z"});
    REQUIRE(fake.wait_for_webhooks(1));

    auto const before = std::chrono::steady_clock::now();
    manager.stop();
    auto const elapsed =
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - before);
    CHECK(elapsed < std::chrono::milliseconds(900));

    CHECK((fake.webhook_attempts()) <= (2));
}

TEST_CASE("email alert delivers the message and the configured account")
{
    auto dir = unique_temp_dir();
    auto cfg = email_config();
    FakeTransport fake;
    AlertManager manager(cfg, dir, fake.transport());
    manager.start();
    manager.enqueue(AlertEvent{"s1", "api", "up", "down", "disk full", 12.5, "2026-11-30T00:00:00Z"});
    manager.stop();

    auto const accounts = fake.accounts();
    REQUIRE((accounts.size()) == (1));
    CHECK((accounts[0].smtp_url) == (cfg.email.smtp_url));
    CHECK((accounts[0].username) == ("u"));

    auto const mails = fake.sent_mails();
    REQUIRE((mails.size()) == (1));
    auto const & mail = mails.front();
    CHECK(mail.find("From: pinghq@example.com\r\n") != std::string::npos);
    CHECK(mail.find("To: ops@example.com\r\n") != std::string::npos);
    CHECK(mail.find("Subject: [pinghq] api down\r\n") != std::string::npos);
    CHECK(mail.find("Content-Type: text/plain; charset=utf-8\r\n") != std::string::npos);
    CHECK(mail.find("\r\n\r\n") != std::string::npos);
    CHECK(mail.find("service_id: s1") != std::string::npos);
    CHECK(mail.find("previous_state: up") != std::string::npos);
    CHECK(mail.find("error_message: disk full") != std::string::npos);
    CHECK(mail.find("latency_ms: 12.5") != std::string::npos);
    CHECK(mail.find("timestamp: 2026-11-30T00:00:00Z") != std::string::npos);
    CHECK(mail.find(cfg.email.password) == std::string::npos);
    CHECK(fake.urls().empty());
}

TEST_CASE("email alert and webhook channel both deliver")
{
    auto dir        = unique_temp_dir();
    auto cfg        = email_config();
    cfg.webhook_url = "https://hooks.example.com/x";
    FakeTransport fake;
    AlertManager manager(cfg, dir, fake.transport());
    manager.start();
    manager.enqueue(AlertEvent{"s1", "api", "up", "down", "err", 1.5, "2026-11-30T00:00:00Z"});
    manager.stop();

    REQUIRE((fake.urls().size()) == (1));
    REQUIRE((fake.sent_mails().size()) == (1));
    CHECK(fake.payloads()[0].find("\"service_id\": \"s1\"") != std::string::npos);
    CHECK(fake.sent_mails()[0].find("Subject: [pinghq] api down") != std::string::npos);
}

TEST_CASE("email alert is delivered once when the webhook fails")
{
    auto dir        = unique_temp_dir();
    auto cfg        = email_config();
    cfg.webhook_url = "https://hooks.example.com/x";
    cfg.max_retries = 0;
    FakeTransport fake;
    fake.fail_webhook = true;
    fake.fail_email   = false;
    AlertManager manager(cfg, dir, fake.transport());
    manager.start();
    manager.enqueue(AlertEvent{"s1", "api", "up", "down", "err", 1.5, "2026-11-30T00:00:00Z"});
    manager.stop();

    CHECK((fake.urls().size()) == (1));
    CHECK((fake.sent_mails().size()) == (1));
}

TEST_CASE("email alert sanitizes header injection")
{
    auto dir = unique_temp_dir();
    FakeTransport fake;
    AlertManager manager(email_config(), dir, fake.transport());
    manager.start();
    manager.enqueue(
        AlertEvent{
            "s1",
            "api\r\nBcc: evil@example.com",
            "up",
            "down",
            "line1\nInjected: yes\rX-Tag: y",
            1.5,
            "2026-11-30T00:00:00Z"});
    manager.stop();

    auto const mails = fake.sent_mails();
    REQUIRE((mails.size()) == (1));
    auto const & mail = mails.front();
    CHECK(mail.find("\r\nBcc:") == std::string::npos);
    CHECK(mail.find("\r\nInjected:") == std::string::npos);
    CHECK(mail.find("\r\nX-Tag:") == std::string::npos);
    CHECK(mail.find("\nBcc:") == std::string::npos);
    CHECK(mail.find("Subject: [pinghq] api  Bcc: evil@example.com down\r\n") != std::string::npos);
    CHECK(mail.find("error_message: line1 Injected: yes X-Tag: y\r\n") != std::string::npos);
    CHECK((std::count(mail.begin(), mail.end(), '\r')) == (std::count(mail.begin(), mail.end(), '\n')));
}

TEST_CASE("email alert truncates an overlong subject")
{
    auto dir = unique_temp_dir();
    FakeTransport fake;
    AlertManager manager(email_config(), dir, fake.transport());
    manager.start();
    manager.enqueue(AlertEvent{"s1", std::string(300, 'x'), "up", "down", "err", 1.5, "2026-11-30T00:00:00Z"});
    manager.stop();

    auto const mails = fake.sent_mails();
    REQUIRE((mails.size()) == (1));
    auto const & mail        = mails.front();
    auto const subject_begin = mail.find("Subject: ");
    REQUIRE(subject_begin != std::string::npos);
    auto const subject_end = mail.find("\r\n", subject_begin);
    REQUIRE(subject_end != std::string::npos);
    CHECK((subject_end - subject_begin) <= (200));
}

TEST_CASE("email alert truncates an overlong UTF-8 subject at a codepoint boundary")
{
    auto dir       = unique_temp_dir();
    auto const cfg = email_config();
    FakeTransport fake;

    auto const subject_for = [&dir, &cfg, &fake](std::string const & service_name) {
        AlertManager manager(cfg, dir, fake.transport());
        manager.start();
        manager.enqueue(AlertEvent{"s1", service_name, "up", "down", "err", 1.5, "2026-11-30T00:00:00Z"});
        manager.stop();

        auto const mails = fake.sent_mails();
        REQUIRE(!mails.empty());
        auto const & mail = mails.back();
        auto const begin  = mail.find("Subject: ");
        REQUIRE(begin != std::string::npos);
        auto const end = mail.find("\r\n", begin);
        REQUIRE(end != std::string::npos);
        CHECK((end - begin) <= (200));
        return mail.substr(begin, end - begin);
    };

    std::string const euro = "\xE2\x82\xAC"; // three UTF-8 bytes
    std::string long_name;
    for (int i = 0; i < 100; ++i) {
        long_name += euro;
    }
    std::string euros;
    for (int i = 0; i < 60; ++i) {
        euros += euro;
    }
    std::string const prefix = "Subject: [pinghq] ";

    SECTION("cut inside a multibyte codepoint")
    {
        // The cut lands after two of the euro sign's three bytes; the partial
        // codepoint must be dropped in full.
        auto const line = subject_for(long_name);
        CHECK(is_valid_utf8(line));
        CHECK((line) == (prefix + euros));
    }

    SECTION("cut exactly after a complete multibyte codepoint")
    {
        // Two ASCII bytes shift the cut onto a codepoint boundary; the last
        // complete codepoint must survive intact.
        auto const line = subject_for("ab" + long_name);
        CHECK(is_valid_utf8(line));
        CHECK((line) == (prefix + "ab" + euros));
    }
}

TEST_CASE("email alert retries both channels together")
{
    auto dir        = unique_temp_dir();
    auto cfg        = email_config();
    cfg.webhook_url = "https://hooks.example.com/x";
    cfg.max_retries = 1;
    FakeTransport fake;
    fake.fail_webhook = true;
    fake.fail_email   = true;
    AlertManager manager(cfg, dir, fake.transport());
    manager.start();
    manager.enqueue(AlertEvent{"s1", "api", "up", "down", "err", 1.5, "2026-11-30T00:00:00Z"});
    REQUIRE(fake.wait_for_attempts(4));
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    manager.stop();

    // One attempt is webhook + email; a failure retries both channels.
    CHECK((fake.urls().size()) == (2));
    CHECK((fake.sent_mails().size()) == (2));
}

TEST_CASE("email alert without credentials omits config")
{
    auto dir = unique_temp_dir();
    auto cfg = email_config();
    cfg.email.username.clear();
    cfg.email.password.clear();
    FakeTransport fake;
    AlertManager manager(cfg, dir, fake.transport());
    manager.start();
    manager.enqueue(AlertEvent{"s1", "api", "up", "down", "err", 1.5, "2026-11-30T00:00:00Z"});
    manager.stop();

    auto const accounts = fake.accounts();
    REQUIRE((accounts.size()) == (1));
    CHECK(accounts[0].username.empty());
    REQUIRE((fake.sent_mails().size()) == (1));
}

TEST_CASE("alert payload carries flap kind and counts")
{
    auto dir = unique_temp_dir();
    FakeTransport fake;
    AlertManager manager(test_config(), dir, fake.transport());
    manager.start();

    AlertEvent event;
    event.service_id       = "api";
    event.service_name     = "API";
    event.previous_state   = "down";
    event.current_state    = "down";
    event.kind             = AlertEventKind::FlapStart;
    event.transition_count = 4;
    event.window_seconds   = 900;
    manager.enqueue(std::move(event));
    manager.stop();

    auto const payloads = fake.payloads();
    REQUIRE((payloads.size()) == (1));
    auto const & payload = payloads.front();
    CHECK(payload.find("\"kind\": \"flap_start\"") != std::string::npos);
    CHECK(payload.find("\"transition_count\": 4") != std::string::npos);
    CHECK(payload.find("\"window_seconds\": 900") != std::string::npos);
    CHECK(payload.find("\"episode_seconds\": 0") != std::string::npos);
    CHECK(payload.find("\"current_state\": \"down\"") != std::string::npos);
}

TEST_CASE("flap e-mail subject uses flapping and stabilized")
{
    auto dir = unique_temp_dir();
    auto cfg = email_config();
    FakeTransport fake;
    AlertManager manager(cfg, dir, fake.transport());
    manager.start();

    AlertEvent start;
    start.service_id       = "api";
    start.service_name     = "API";
    start.current_state    = "down";
    start.kind             = AlertEventKind::FlapStart;
    start.transition_count = 4;
    start.window_seconds   = 900;
    manager.enqueue(std::move(start));
    manager.stop();
    auto mails = fake.sent_mails();
    REQUIRE((mails.size()) == (1));
    CHECK(mails.front().find("Subject: [pinghq] API flapping\r\n") != std::string::npos);
    CHECK(mails.front().find("kind: flap_start") != std::string::npos);
    CHECK(mails.front().find("transition_count: 4") != std::string::npos);

    AlertManager stop_manager(cfg, dir, fake.transport());
    stop_manager.start();
    AlertEvent stop;
    stop.service_id       = "api";
    stop.service_name     = "API";
    stop.current_state    = "up";
    stop.kind             = AlertEventKind::FlapStop;
    stop.transition_count = 5;
    stop.episode_seconds  = 600;
    stop_manager.enqueue(std::move(stop));
    stop_manager.stop();
    mails = fake.sent_mails();
    REQUIRE((mails.size()) == (2));
    CHECK(mails.back().find("Subject: [pinghq] API stabilized\r\n") != std::string::npos);
    CHECK(mails.back().find("kind: flap_stop") != std::string::npos);
    CHECK(mails.back().find("episode_seconds: 600") != std::string::npos);
}

TEST_CASE("alert payload escapes every json control character")
{
    auto dir = unique_temp_dir();
    FakeTransport fake;
    AlertManager manager(test_config(), dir, fake.transport());
    manager.start();
    manager.enqueue(
        AlertEvent{
            "svc",
            "Name",
            "up",
            "down",
            "a\bb\fc\rd\te"
            "\x01"
            "f",
            1.0,
            "2026-11-29T00:00:00Z"});
    manager.stop();

    REQUIRE((fake.payloads().size()) == (1));
    CHECK(fake.payloads()[0].find("\"error_message\": \"a\\bb\\fc\\rd\\te\\u0001f\"") != std::string::npos);
}

TEST_CASE("alert payload renders non-finite latency as 0.0")
{
    auto dir = unique_temp_dir();
    FakeTransport fake;
    AlertManager manager(test_config(), dir, fake.transport());
    manager.start();
    manager.enqueue(
        AlertEvent{
            "svc", "Name", "up", "down", "err", std::numeric_limits<double>::quiet_NaN(), "2026-11-29T00:00:00Z"});
    manager.stop();

    REQUIRE((fake.payloads().size()) == (1));
    CHECK(fake.payloads()[0].find("\"latency_ms\": 0.0") != std::string::npos);
}

TEST_CASE("alert manager ignores events enqueued after stop")
{
    auto dir = unique_temp_dir();
    FakeTransport fake;
    AlertManager manager(test_config(), dir, fake.transport());
    manager.start();
    manager.stop();
    manager.enqueue(AlertEvent{"svc", "Name", "up", "down", "late", 1.0, "2026-11-29T00:00:00Z"});

    CHECK((fake.webhook_attempts()) == (0));
}
