// Copyright 2026 Jens A. Koch.
// SPDX-License-Identifier: MIT
// This file is part of jakoch/pinghq.

#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <optional>
#include <span>
#include <string>
#include <utility>

#include "core/check/Ping.h"

namespace
{

    std::uint16_t read_u16_be(std::span<std::uint8_t const> data, std::size_t offset)
    {
        std::uint16_t value = 0;
        std::memcpy(&value, data.subspan(offset, sizeof(value)).data(), sizeof(value));
        // Same as ntohs(), without a platform socket header: PingShared.cpp is
        // also built for Windows, where ntohs() lives in winsock2.h.
        if constexpr (std::endian::native == std::endian::little) {
            value = static_cast<std::uint16_t>((value >> 8) | (value << 8));
        }
        return value;
    }

    constexpr std::size_t icmp_header_size     = 8;
    constexpr std::size_t ipv4_min_header_size = 20;
    constexpr std::size_t ipv6_header_size     = 40;

    // ICMP and ICMPv6 error types as protocol numbers, so this file needs no
    // platform socket headers (Linux and Windows use the same values).
    constexpr std::uint8_t icmp4_destination_unreachable = 3;
    constexpr std::uint8_t icmp4_time_exceeded           = 11;
    constexpr std::uint8_t icmp6_destination_unreachable = 1;
    constexpr std::uint8_t icmp6_time_exceeded           = 3;

} // namespace

std::uint16_t icmp_checksum(std::span<std::uint8_t const> data)
{
    std::uint32_t sum = 0;
    std::size_t index = 0;
    for (; index + 1 < data.size(); index += 2) {
        sum += read_u16_be(data, index);
    }
    if (index < data.size()) {
        // Odd trailing byte: pad with a zero low byte.
        sum += static_cast<std::uint32_t>(data.subspan(index).front()) << 8;
    }
    while ((sum >> 16) != 0) {
        sum = (sum & 0xFFFF) + (sum >> 16);
    }
    return static_cast<std::uint16_t>(~sum);
}

bool is_echo_reply(std::span<std::uint8_t const> packet, PingFamily family, std::uint16_t id, std::uint16_t sequence)
{
    if (packet.size() < icmp_header_size) {
        return false;
    }
    std::uint8_t const expected_type = family == PingFamily::V4 ? 0 : 129;
    if (packet.front() != expected_type) {
        return false;
    }
    return read_u16_be(packet, 4) == id && read_u16_be(packet, 6) == sequence;
}

std::optional<std::pair<std::uint16_t, std::uint16_t>> embedded_echo_ids(
    std::span<std::uint8_t const> packet, PingFamily family)
{
    std::size_t offset = icmp_header_size;
    if (family == PingFamily::V4) {
        if (packet.size() < offset + 1) {
            return std::nullopt;
        }
        std::size_t const inner_header = static_cast<std::size_t>(packet.subspan(offset).front() & 0x0F) * 4;
        if (inner_header < ipv4_min_header_size) {
            return std::nullopt;
        }
        offset += inner_header;
    } else {
        offset += ipv6_header_size; // fixed IPv6 header
    }
    if (packet.size() < offset + icmp_header_size) {
        return std::nullopt;
    }
    return std::pair{read_u16_be(packet, offset + 4), read_u16_be(packet, offset + 6)};
}

std::string icmp_error_message(
    std::span<std::uint8_t const> packet, PingFamily family, std::uint16_t id, std::uint16_t sequence)
{
    if (packet.size() < icmp_header_size) {
        return {};
    }
    std::uint8_t const type = packet.front();
    bool const unreachable =
        family == PingFamily::V4 ? type == icmp4_destination_unreachable : type == icmp6_destination_unreachable;
    bool const time_exceeded = family == PingFamily::V4 ? type == icmp4_time_exceeded : type == icmp6_time_exceeded;
    if (!unreachable && !time_exceeded) {
        return {};
    }
    auto const embedded = embedded_echo_ids(packet, family);
    if (!embedded || embedded->first != id || embedded->second != sequence) {
        return {};
    }
    return unreachable ? "destination unreachable" : "time exceeded";
}
