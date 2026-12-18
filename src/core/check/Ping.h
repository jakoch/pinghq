// Copyright 2026 Jens A. Koch.
// SPDX-License-Identifier: MIT
// This file is part of jakoch/pinghq.

#pragma once

#include <chrono>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <utility>

enum class PingFamily : std::uint8_t
{
    V4,
    V6
};

struct PingResult
{
        bool reachable = false;
        std::chrono::microseconds rtt{};
        int ttl = 0; // 0 when the platform does not expose it
        std::string error_message;
};

// The timeout bounds address attempts and send/receive. Name resolution is a
// blocking getaddrinfo() call that cannot be interrupted, so a hung resolver
// can exceed the timeout; this is a documented limit, not handled here.
PingResult ping_host(std::string const & host, std::chrono::milliseconds timeout);

// Exposed for tests: Internet checksum (RFC 1071), echo-reply validation and
// ICMP error parsing.
std::uint16_t icmp_checksum(std::span<std::uint8_t const> data);
bool is_echo_reply(std::span<std::uint8_t const> packet, PingFamily family, std::uint16_t id, std::uint16_t sequence);

// Id and sequence of the echo header carried inside an ICMP error packet, or
// std::nullopt when the packet is too short to hold the embedded headers.
std::optional<std::pair<std::uint16_t, std::uint16_t>> embedded_echo_ids(
    std::span<std::uint8_t const> packet, PingFamily family);

// Human-readable message for a destination-unreachable or time-exceeded packet
// that refers to the given echo id and sequence; empty otherwise.
std::string icmp_error_message(
    std::span<std::uint8_t const> packet, PingFamily family, std::uint16_t id, std::uint16_t sequence);
