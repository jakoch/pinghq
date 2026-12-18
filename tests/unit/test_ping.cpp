// Copyright 2026 Jens A. Koch.
// SPDX-License-Identifier: MIT
// This file is part of jakoch/pinghq.

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <vector>

#include "core/check/Ping.h"

namespace
{

    // ICMP sockets need privileges (CAP_NET_RAW or a ping group). Sandboxes
    // without them report a permission or socket-creation error rather than a
    // real ping failure, so the loopback tests skip those environments.
    bool icmp_unavailable(PingResult const & result)
    {
        if (result.reachable) {
            return false;
        }
        return result.error_message.starts_with("permission denied") ||
               result.error_message.starts_with("socket error:");
    }

} // namespace

TEST_CASE("icmp checksum matches the reference value")
{
    std::array<std::uint8_t, 8> const echo_request{0x08, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x01};
    CHECK((icmp_checksum(echo_request) == (0xF7FD)));

    // RFC 1071 pads an odd trailing octet as the high-order byte (0x0100), so
    // the checksum is 0xFEFF; low-order padding would give 0xFFFE instead.
    std::array<std::uint8_t, 1> const odd{0x01};
    CHECK((icmp_checksum(odd) == (0xFEFF)));
}

TEST_CASE("echo reply validation rejects mismatches and short packets")
{
    std::array<std::uint8_t, 8> const reply{0x00, 0x00, 0x00, 0x00, 0x00, 0x07, 0x00, 0x03};
    CHECK(is_echo_reply(reply, PingFamily::V4, 7, 3));
    CHECK_FALSE(is_echo_reply(reply, PingFamily::V4, 8, 3));
    CHECK_FALSE(is_echo_reply(reply, PingFamily::V4, 7, 4));
    std::array<std::uint8_t, 4> const truncated{0x00, 0x00, 0x00, 0x00};
    CHECK_FALSE(is_echo_reply(truncated, PingFamily::V4, 7, 3));
    std::array<std::uint8_t, 8> const reply6{129, 0x00, 0x00, 0x00, 0x00, 0x07, 0x00, 0x03};
    CHECK(is_echo_reply(reply6, PingFamily::V6, 7, 3));
    CHECK_FALSE(is_echo_reply(reply6, PingFamily::V4, 7, 3));
}

TEST_CASE("ping loopback ipv4")
{
    PingResult const result = ping_host("127.0.0.1", std::chrono::milliseconds(1000));
    if (icmp_unavailable(result)) {
        return;
    }
    CHECK(result.reachable);
    CHECK(result.error_message.empty());
    CHECK(result.rtt < std::chrono::seconds(1));
}

TEST_CASE("ping loopback ipv6")
{
    PingResult const result = ping_host("::1", std::chrono::milliseconds(1000));
    if (icmp_unavailable(result)) {
        return;
    }
    CHECK(result.reachable);
    CHECK(result.error_message.empty());
    CHECK(result.rtt < std::chrono::seconds(1));
}

TEST_CASE("ping rejects an empty host")
{
    PingResult const result = ping_host("", std::chrono::milliseconds(100));
    CHECK_FALSE(result.reachable);
    CHECK((result.error_message == "cannot resolve host"));
}

TEST_CASE("ping timeout is bounded")
{
    auto const start        = std::chrono::steady_clock::now();
    PingResult const result = ping_host("203.0.113.1", std::chrono::milliseconds(200));
    auto const elapsed      = std::chrono::steady_clock::now() - start;
    CHECK_FALSE(result.reachable);
    CHECK(elapsed < std::chrono::seconds(5));
}

TEST_CASE("ping with a zero timeout gives up before sending")
{
    PingResult const result = ping_host("127.0.0.1", std::chrono::milliseconds(0));
    CHECK_FALSE(result.reachable);
#ifndef _WIN32
    CHECK((result.error_message == "timeout"));
#else
    // The Windows ICMP API reports its own status text for a zero timeout.
    CHECK_FALSE(result.error_message.empty());
#endif
}

namespace
{

    // Outer ICMP error header: type, code, checksum and the unused word.
    void append_icmp_header(std::vector<std::uint8_t>& packet, std::uint8_t type, std::uint8_t code)
    {
        packet.insert(packet.end(), {type, code, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00});
    }

    // Minimal IPv4 header; ihl_words is the header length in 32-bit words.
    void append_ipv4_header(std::vector<std::uint8_t>& packet, std::uint8_t ihl_words = 5)
    {
        packet.push_back(static_cast<std::uint8_t>(0x40 | ihl_words)); // version 4 + IHL
        packet.insert(packet.end(), (static_cast<std::size_t>(ihl_words) * 4) - 1, 0x00);
    }

    // Fixed 40-byte IPv6 header; the parser assumes this size for the inner packet.
    void append_ipv6_header(std::vector<std::uint8_t>& packet)
    {
        packet.push_back(0x60); // version 6
        packet.insert(packet.end(), 39, 0x00);
    }

    // Echo header with big-endian id and sequence, the two fields the parser reads.
    void append_echo_header(
        std::vector<std::uint8_t>& packet, std::uint8_t type, std::uint16_t id, std::uint16_t sequence)
    {
        packet.insert(packet.end(), {type, 0x00, 0x00, 0x00});
        packet.push_back(static_cast<std::uint8_t>(id >> 8));
        packet.push_back(static_cast<std::uint8_t>(id & 0xFF));
        packet.push_back(static_cast<std::uint8_t>(sequence >> 8));
        packet.push_back(static_cast<std::uint8_t>(sequence & 0xFF));
    }

} // namespace

TEST_CASE("icmp error maps an IPv4 destination unreachable for the matching echo")
{
    std::vector<std::uint8_t> packet;
    append_icmp_header(packet, 3, 1); // destination unreachable, host unreachable
    append_ipv4_header(packet);
    append_echo_header(packet, 8, 0x1234, 0x0002);

    CHECK((icmp_error_message(packet, PingFamily::V4, 0x1234, 2)) == ("destination unreachable"));
    CHECK(icmp_error_message(packet, PingFamily::V4, 0x1235, 2).empty());
    CHECK(icmp_error_message(packet, PingFamily::V4, 0x1234, 3).empty());
}

TEST_CASE("icmp error maps IPv4 time exceeded with an option-bearing inner header")
{
    std::vector<std::uint8_t> packet;
    append_icmp_header(packet, 11, 0); // time exceeded
    append_ipv4_header(packet, 6);     // IHL 6: 24-byte inner header
    append_echo_header(packet, 8, 0x0007, 0x0009);

    CHECK((icmp_error_message(packet, PingFamily::V4, 7, 9)) == ("time exceeded"));
}

TEST_CASE("icmp error rejects a truncated inner header")
{
    // Outer header only: there is no inner IP header.
    std::vector<std::uint8_t> packet;
    append_icmp_header(packet, 3, 0);
    CHECK(icmp_error_message(packet, PingFamily::V4, 0, 0).empty());
    CHECK_FALSE(embedded_echo_ids(packet, PingFamily::V4).has_value());

    // The inner IPv4 header claims 20 bytes but only 4 are present.
    packet.insert(packet.end(), {0x45, 0x00, 0x00, 0x00});
    CHECK(icmp_error_message(packet, PingFamily::V4, 0, 0).empty());
    CHECK_FALSE(embedded_echo_ids(packet, PingFamily::V4).has_value());

    // The embedded echo header is cut in half.
    std::vector<std::uint8_t> short_echo;
    append_icmp_header(short_echo, 3, 0);
    append_ipv4_header(short_echo);
    short_echo.insert(short_echo.end(), {0x08, 0x00, 0x00, 0x00});
    CHECK_FALSE(embedded_echo_ids(short_echo, PingFamily::V4).has_value());

    // IPv6 error whose inner header is shorter than the fixed 40 bytes.
    std::vector<std::uint8_t> packet6;
    append_icmp_header(packet6, 1, 0);
    packet6.insert(packet6.end(), 20, 0x00);
    CHECK_FALSE(embedded_echo_ids(packet6, PingFamily::V6).has_value());
}

TEST_CASE("icmp error maps IPv6 destination unreachable with the fixed inner header")
{
    std::vector<std::uint8_t> packet;
    append_icmp_header(packet, 1, 4); // destination unreachable, port unreachable
    append_ipv6_header(packet);
    append_echo_header(packet, 128, 0x4321, 0x0005);

    CHECK((icmp_error_message(packet, PingFamily::V6, 0x4321, 5)) == ("destination unreachable"));
    CHECK(icmp_error_message(packet, PingFamily::V6, 0x4321, 6).empty());
}

TEST_CASE("icmp error maps IPv6 time exceeded")
{
    std::vector<std::uint8_t> packet;
    append_icmp_header(packet, 3, 0); // time exceeded
    append_ipv6_header(packet);
    append_echo_header(packet, 128, 0x1111, 0x2222);

    CHECK((icmp_error_message(packet, PingFamily::V6, 0x1111, 0x2222)) == ("time exceeded"));
}

TEST_CASE("icmp error ignores a non-error type")
{
    std::vector<std::uint8_t> packet;
    append_icmp_header(packet, 0, 0); // echo reply, not an error
    append_ipv4_header(packet);
    append_echo_header(packet, 8, 1, 1);

    CHECK(icmp_error_message(packet, PingFamily::V4, 1, 1).empty());
}
