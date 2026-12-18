// Copyright 2026 Jens A. Koch.
// SPDX-License-Identifier: MIT
// This file is part of jakoch/pinghq.

// clang-format off
// winsock2.h must be included before windows.h, which iphlpapi.h pulls in.
#include <winsock2.h>
#include <ws2tcpip.h>

#include <iphlpapi.h>

#include <icmpapi.h>
// clang-format on

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <string>

#include "core/check/Ping.h"

namespace
{

    constexpr std::size_t kPayloadSize = 32;
    // Holds one ICMP_ECHO_REPLY or ICMPV6_ECHO_REPLY plus the echoed payload and
    // an ICMP error message; both APIs require roughly that much space.
    constexpr std::size_t kReplyBufferSize = 1024;

    // WSAStartup()/WSACleanup() are required by getaddrinfo() on Windows.
    class WinsockScope
    {
        public:
            WinsockScope()
            {
                WSADATA data{};
                error_ = WSAStartup(MAKEWORD(2, 2), &data);
            }

            ~WinsockScope()
            {
                if (error_ == 0) {
                    WSACleanup();
                }
            }

            WinsockScope(WinsockScope const &)            = delete;
            WinsockScope& operator=(WinsockScope const &) = delete;
            WinsockScope(WinsockScope&&)                  = delete;
            WinsockScope& operator=(WinsockScope&&)       = delete;

            [[nodiscard]] int error() const
            {
                return error_;
            }

        private:
            int error_ = 0;
    };

    class AddrinfoScope
    {
        public:
            explicit AddrinfoScope(addrinfo* addresses) : addresses_(addresses)
            {
            }

            ~AddrinfoScope()
            {
                if (addresses_ != nullptr) {
                    freeaddrinfo(addresses_);
                }
            }

            AddrinfoScope(AddrinfoScope const &)            = delete;
            AddrinfoScope& operator=(AddrinfoScope const &) = delete;
            AddrinfoScope(AddrinfoScope&&)                  = delete;
            AddrinfoScope& operator=(AddrinfoScope&&)       = delete;

        private:
            addrinfo* addresses_;
    };

    class IcmpHandleScope
    {
        public:
            explicit IcmpHandleScope(HANDLE handle) : handle_(handle)
            {
            }

            ~IcmpHandleScope()
            {
                if (handle_ != INVALID_HANDLE_VALUE) {
                    IcmpCloseHandle(handle_);
                }
            }

            IcmpHandleScope(IcmpHandleScope const &)            = delete;
            IcmpHandleScope& operator=(IcmpHandleScope const &) = delete;
            IcmpHandleScope(IcmpHandleScope&&)                  = delete;
            IcmpHandleScope& operator=(IcmpHandleScope&&)       = delete;

            [[nodiscard]] HANDLE get() const
            {
                return handle_;
            }
            [[nodiscard]] bool valid() const
            {
                return handle_ != INVALID_HANDLE_VALUE;
            }

        private:
            HANDLE handle_;
    };

    PingResult map_error(DWORD status)
    {
        switch (status) {
        case IP_REQ_TIMED_OUT:
        case ERROR_TIMEOUT:
            return {false, {}, 0, "timeout"};
        case IP_DEST_NET_UNREACHABLE:
        case IP_DEST_HOST_UNREACHABLE:
            return {false, {}, 0, "destination unreachable"};
        case IP_TTL_EXPIRED_TRANSIT:
            return {false, {}, 0, "time exceeded"};
        default:
            return {false, {}, 0, "ICMP error: " + std::to_string(status)};
        }
    }

    std::chrono::microseconds round_trip_time_to_duration(DWORD round_trip_time)
    {
        // RoundTripTime is an unsigned millisecond count. The int64 conversion
        // is therefore non-negative, and the assertion proves the product
        // cannot overflow the microsecond representation.
        static_assert(
            static_cast<std::uint64_t>(std::numeric_limits<DWORD>::max()) * 1000 <=
                static_cast<std::uint64_t>(std::numeric_limits<std::chrono::microseconds::rep>::max()),
            "round trip time in microseconds must fit into std::chrono::microseconds");
        return std::chrono::microseconds(static_cast<std::int64_t>(round_trip_time) * 1000);
    }

    PingResult map_reply(DWORD status, DWORD round_trip_time, int ttl)
    {
        if (status == IP_SUCCESS) {
            return {true, round_trip_time_to_duration(round_trip_time), ttl, {}};
        }
        return map_error(status);
    }

    DWORD milliseconds_to_dword(std::chrono::milliseconds duration)
    {
        auto const count = duration.count();
        if (count <= 0) {
            return 0;
        }
        if (count > static_cast<std::int64_t>(std::numeric_limits<DWORD>::max())) {
            return std::numeric_limits<DWORD>::max();
        }
        return static_cast<DWORD>(count);
    }

    PingResult ping_v4(sockaddr_in const & destination, std::chrono::milliseconds remaining)
    {
        IcmpHandleScope const handle(IcmpCreateFile());
        if (!handle.valid()) {
            return {false, {}, 0, "socket error: " + std::to_string(GetLastError())};
        }

        std::array<std::uint8_t, kPayloadSize> payload{};
        alignas(std::max_align_t) std::array<std::uint8_t, kReplyBufferSize> reply_buffer{};

        DWORD const reply_count = IcmpSendEcho(
            handle.get(),
            destination.sin_addr.s_addr,
            payload.data(),
            static_cast<WORD>(payload.size()),
            nullptr,
            reply_buffer.data(),
            static_cast<DWORD>(reply_buffer.size()),
            milliseconds_to_dword(remaining));
        if (reply_count == 0) {
            return map_error(GetLastError());
        }

        auto const * reply = reinterpret_cast<ICMP_ECHO_REPLY const *>(reply_buffer.data());
        return map_reply(reply->Status, reply->RoundTripTime, static_cast<int>(reply->Options.Ttl));
    }

    PingResult ping_v6(sockaddr_in6* destination, std::chrono::milliseconds remaining)
    {
        IcmpHandleScope const handle(Icmp6CreateFile());
        if (!handle.valid()) {
            return {false, {}, 0, "socket error: " + std::to_string(GetLastError())};
        }

        // Unspecified source address: let the stack pick the outgoing interface.
        sockaddr_in6 source{};
        source.sin6_family = AF_INET6;

        std::array<std::uint8_t, kPayloadSize> payload{};
        alignas(std::max_align_t) std::array<std::uint8_t, kReplyBufferSize> reply_buffer{};

        DWORD const reply_count = Icmp6SendEcho2(
            handle.get(),
            nullptr,
            nullptr,
            nullptr,
            &source,
            destination,
            payload.data(),
            static_cast<WORD>(payload.size()),
            nullptr,
            reply_buffer.data(),
            static_cast<DWORD>(reply_buffer.size()),
            milliseconds_to_dword(remaining));
        if (reply_count == 0) {
            return map_error(GetLastError());
        }

        // ICMPV6_ECHO_REPLY carries no IP options, so the hop limit is not exposed.
        auto const * reply = reinterpret_cast<ICMPV6_ECHO_REPLY const *>(reply_buffer.data());
        return map_reply(reply->Status, reply->RoundTripTime, 0);
    }

} // namespace

PingResult ping_host(std::string const & host, std::chrono::milliseconds timeout)
{
    // getaddrinfo() treats an empty node inconsistently across platforms.
    if (host.empty()) {
        return {false, {}, 0, "cannot resolve host"};
    }

    // One deadline for every address attempt; resolution is not interruptible.
    auto const deadline = std::chrono::steady_clock::now() + timeout;

    WinsockScope const winsock;
    if (winsock.error() != 0) {
        return {false, {}, 0, "WSAStartup failed: " + std::to_string(winsock.error())};
    }

    addrinfo hints{};
    hints.ai_family   = AF_UNSPEC;
    hints.ai_socktype = SOCK_DGRAM;

    addrinfo* addresses = nullptr;
    if (getaddrinfo(host.c_str(), nullptr, &hints, &addresses) != 0) {
        return {false, {}, 0, "cannot resolve host"};
    }
    AddrinfoScope const resolved(addresses);

    PingResult last_result{false, {}, 0, "timeout"};
    for (addrinfo* entry = addresses; entry != nullptr; entry = entry->ai_next) {
        auto const remaining =
            std::chrono::duration_cast<std::chrono::milliseconds>(deadline - std::chrono::steady_clock::now());
        if (remaining.count() <= 0) {
            break;
        }

        PingResult result;
        if (entry->ai_family == AF_INET) {
            result = ping_v4(*reinterpret_cast<sockaddr_in const *>(entry->ai_addr), remaining);
        } else if (entry->ai_family == AF_INET6) {
            result = ping_v6(reinterpret_cast<sockaddr_in6*>(entry->ai_addr), remaining);
        } else {
            continue;
        }

        if (result.reachable) {
            return result;
        }
        last_result = result;
    }

    return last_result;
}
