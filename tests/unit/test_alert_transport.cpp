// Copyright 2026 Jens A. Koch.
// SPDX-License-Identifier: MIT
// This file is part of jakoch/pinghq.

#include <catch2/catch_test_macros.hpp>

#include <string>

#include "core/alert/AlertTransport.h"
#include "core/config/Config.h"
#include "local_http_server.h"

#ifndef _WIN32
    #include <cstddef>
    #include <cstdint>
    #include <mutex>
    #include <netinet/in.h>
    #include <stdexcept>
    #include <string_view>
    #include <sys/poll.h>
    #include <sys/socket.h>
    #include <thread>
    #include <unistd.h>
#endif

TEST_CASE("alert transport webhook reports success on 200")
{
    LocalHttpServer const server;
    AlertTransport const transport = AlertTransport::native();

    DeliveryResult const result = transport.webhook(server.url(), R"({"event":"down"})", 5);

    CHECK(result.ok);
    CHECK(result.error_message.empty());
    auto const bodies = server.bodies();
    REQUIRE((bodies.size()) == (1));
    CHECK((bodies.front()) == (R"({"event":"down"})"));
}

TEST_CASE("alert transport webhook reports the HTTP status on failure")
{
    LocalHttpServer server;
    server.respond(500);
    AlertTransport const transport = AlertTransport::native();

    DeliveryResult const result = transport.webhook(server.url(), "{}", 5);

    CHECK_FALSE(result.ok);
    CHECK(result.error_message.contains("500"));
}

TEST_CASE("alert transport webhook fails when the port is closed")
{
    std::string url;
#ifndef _WIN32
    // Hold a bound, non-listening socket open: connecting to it is refused
    // deterministically, unlike a port freed by a destroyed server.
    int const fd = ::socket(AF_INET, SOCK_STREAM, 0);
    REQUIRE(fd >= 0);
    sockaddr_in address{};
    address.sin_family      = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    address.sin_port        = 0;
    REQUIRE(::bind(fd, static_cast<sockaddr*>(static_cast<void*>(&address)), sizeof(address)) == 0);
    socklen_t length = sizeof(address);
    REQUIRE(::getsockname(fd, static_cast<sockaddr*>(static_cast<void*>(&address)), &length) == 0);
    url = "http://127.0.0.1:" + std::to_string(ntohs(address.sin_port)) + "/";
#else
    {
        LocalHttpServer const server;
        url = server.url();
    } // The listener is closed here, so the connection is refused.
#endif
    AlertTransport const transport = AlertTransport::native();

    DeliveryResult const result = transport.webhook(url, "{}", 5);

#ifndef _WIN32
    ::close(fd);
#endif
    CHECK_FALSE(result.ok);
    CHECK_FALSE(result.error_message.empty());
}

#ifndef _WIN32

namespace
{

    // Just enough of RFC 5321 for libcurl to upload one message without TLS or
    // authentication: greeting, EHLO, MAIL FROM, RCPT TO, DATA and QUIT.
    class FakeSmtpServer
    {
        public:
            FakeSmtpServer() : listener_(::socket(AF_INET, SOCK_STREAM, 0))
            {
                if (listener_ < 0) {
                    throw std::runtime_error("cannot create the SMTP listener");
                }
                sockaddr_in address{};
                address.sin_family      = AF_INET;
                address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
                address.sin_port        = 0;
                auto* const raw         = static_cast<sockaddr*>(static_cast<void*>(&address));
                if (::bind(listener_, raw, sizeof(address)) != 0 || ::listen(listener_, 1) != 0) {
                    ::close(listener_);
                    throw std::runtime_error("cannot bind the SMTP listener");
                }
                socklen_t length = sizeof(address);
                if (::getsockname(listener_, raw, &length) != 0) {
                    ::close(listener_);
                    throw std::runtime_error("cannot read the SMTP port");
                }
                port_   = ntohs(address.sin_port);
                thread_ = std::thread([this] {
                    serve();
                });
            }

            ~FakeSmtpServer()
            {
                join();
                if (listener_ >= 0) {
                    ::close(listener_);
                }
            }

            FakeSmtpServer(FakeSmtpServer const &)            = delete;
            FakeSmtpServer& operator=(FakeSmtpServer const &) = delete;
            FakeSmtpServer(FakeSmtpServer&&)                  = delete;
            FakeSmtpServer& operator=(FakeSmtpServer&&)       = delete;

            std::uint16_t port() const
            {
                return port_;
            }

            // Waits for the server thread and returns everything received in DATA.
            std::string received()
            {
                join();
                std::scoped_lock const lock(mutex_);
                return data_;
            }

        private:
            static bool read_line(int fd, std::string& line)
            {
                line.clear();
                while (true) {
                    char c           = 0;
                    auto const count = ::recv(fd, &c, 1, 0);
                    if (count <= 0) {
                        return false;
                    }
                    if (c == '\n') {
                        if (!line.empty() && line.back() == '\r') {
                            line.pop_back();
                        }
                        return true;
                    }
                    line.push_back(c);
                }
            }

            static void send_all(int fd, std::string_view text)
            {
                while (!text.empty()) {
                    auto const count = ::send(fd, text.data(), text.size(), 0);
                    if (count <= 0) {
                        return;
                    }
                    text.remove_prefix(static_cast<std::size_t>(count));
                }
            }

            void serve()
            {
                pollfd descriptor{.fd = listener_, .events = POLLIN, .revents = 0};
                if (::poll(&descriptor, 1, 5000) <= 0) {
                    return;
                }
                int const client = ::accept(listener_, nullptr, nullptr);
                if (client < 0) {
                    return;
                }

                send_all(client, "220 localhost ESMTP\r\n");
                std::string data;
                std::string line;
                bool in_data = false;
                while (read_line(client, line)) {
                    if (in_data) {
                        if (line == ".") {
                            in_data = false;
                            send_all(client, "250 queued\r\n");
                        } else {
                            data += line;
                            data += "\r\n";
                        }
                        continue;
                    }
                    if (line.starts_with("EHLO") || line.starts_with("HELO")) {
                        send_all(client, "250 localhost\r\n");
                    } else if (line.starts_with("MAIL FROM") || line.starts_with("RCPT TO")) {
                        send_all(client, "250 OK\r\n");
                    } else if (line == "DATA") {
                        in_data = true;
                        send_all(client, "354 End data with <CR><LF>.<CR><LF>\r\n");
                    } else if (line == "QUIT") {
                        send_all(client, "221 Bye\r\n");
                        break;
                    } else {
                        send_all(client, "250 OK\r\n");
                    }
                }
                {
                    std::scoped_lock const lock(mutex_);
                    data_ = data;
                }
                ::close(client);
            }

            void join()
            {
                if (thread_.joinable()) {
                    thread_.join();
                }
            }

            int listener_       = -1;
            std::uint16_t port_ = 0;
            std::thread thread_;
            std::mutex mutex_;
            std::string data_;
    };

} // namespace

TEST_CASE("alert transport email delivers through SMTP")
{
    FakeSmtpServer server;

    EmailConfig email;
    email.smtp_url = "smtp://127.0.0.1:" + std::to_string(server.port());
    email.starttls = false;
    email.from     = "pinghq@example.com";
    email.to       = "ops@example.com";

    std::string const mail =
        "From: pinghq@example.com\r\n"
        "To: ops@example.com\r\n"
        "Subject: pinghq transport test\r\n"
        "\r\n"
        "the body line\r\n";

    AlertTransport const transport = AlertTransport::native();
    DeliveryResult const result    = transport.email(email, mail, 5);

    CHECK(result.ok);
    CHECK(result.error_message.empty());
    std::string const received = server.received();
    CHECK(received.contains("Subject: pinghq transport test"));
    CHECK(received.contains("the body line"));
}

TEST_CASE("alert transport email configures credentials without AUTH support")
{
    FakeSmtpServer server;

    EmailConfig email;
    email.smtp_url = "smtp://127.0.0.1:" + std::to_string(server.port());
    email.starttls = false;
    email.from     = "pinghq@example.com";
    email.to       = "ops@example.com";
    email.username = "pinghq";
    email.password = "s3cr3t";

    AlertTransport const transport = AlertTransport::native();
    // The server advertises no AUTH extension, so libcurl sends the message
    // unauthenticated even though credentials are configured.
    DeliveryResult const result = transport.email(email, "Subject: credentials\r\n\r\nbody\r\n", 5);

    CHECK(result.ok);
    CHECK(server.received().contains("Subject: credentials"));
}

TEST_CASE("alert transport email fails when the SMTP port is closed")
{
    EmailConfig email;
    email.smtp_url = "smtp://127.0.0.1:1"; // nothing listens on port 1
    email.starttls = false;
    email.from     = "pinghq@example.com";
    email.to       = "ops@example.com";

    AlertTransport const transport = AlertTransport::native();
    DeliveryResult const result    = transport.email(email, "Subject: unreachable\r\n\r\nbody\r\n", 5);

    CHECK_FALSE(result.ok);
    CHECK_FALSE(result.error_message.empty());
}

#endif // _WIN32
