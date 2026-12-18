// Copyright 2026 Jens A. Koch.
// SPDX-License-Identifier: MIT
// This file is part of jakoch/pinghq.

#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <memory>
#include <netdb.h>
#include <netinet/icmp6.h>
#include <netinet/in.h>
#include <netinet/ip.h>
#include <netinet/ip_icmp.h>
#include <span>
#include <string>
// Linux is the only supported non-Windows platform.
#include <sys/poll.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <unistd.h>
#include <utility>

#include "core/check/Ping.h"

namespace
{

    using Clock = std::chrono::steady_clock;

    constexpr std::size_t icmp_header_size    = 8;
    constexpr std::size_t echo_payload_size   = 8;
    constexpr std::size_t receive_buffer_size = 1500;

    // Raw ICMP sockets see all traffic for the protocol, so every call needs a
    // sequence of its own to tell concurrent checks apart.
    std::uint16_t next_echo_sequence()
    {
        static std::atomic<std::uint16_t> counter{0};
        return counter.fetch_add(1, std::memory_order_relaxed);
    }

    PingResult ping_failure(std::string message)
    {
        PingResult result;
        result.error_message = std::move(message);
        return result;
    }

    PingResult ping_success(std::chrono::microseconds rtt, int ttl)
    {
        PingResult result;
        result.reachable = true;
        result.rtt       = rtt;
        result.ttl       = ttl;
        return result;
    }

    // Closes the ICMP socket on every return path.
    class Socket
    {
        public:
            explicit Socket(int fd) : fd_(fd)
            {
            }

            ~Socket()
            {
                if (fd_ >= 0) {
                    ::close(fd_);
                }
            }

            Socket(Socket const &)            = delete;
            Socket& operator=(Socket const &) = delete;
            Socket(Socket&&)                  = delete;
            Socket& operator=(Socket&&)       = delete;

            [[nodiscard]] int get() const
            {
                return fd_;
            }

        private:
            int fd_;
    };

    int remaining_milliseconds(Clock::time_point deadline)
    {
        auto const remaining = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - Clock::now()).count();
        if (remaining <= 0) {
            return 0;
        }
        return static_cast<int>(std::min<std::int64_t>(remaining, std::numeric_limits<int>::max()));
    }

    std::string socket_error(int error)
    {
        return "socket error: " + std::string(std::strerror(error));
    }

    bool is_permission_error(int error)
    {
        return error == EPERM || error == EACCES;
    }

    int open_socket(int family, int type)
    {
        int const protocol = family == AF_INET6 ? static_cast<int>(IPPROTO_ICMPV6) : static_cast<int>(IPPROTO_ICMP);
        return ::socket(family, type, protocol);
    }

    // The ping socket rewrites the echo id to its local port; replies carry it back.
    bool local_echo_id(int fd, std::uint16_t& id)
    {
        sockaddr_storage local{};
        socklen_t length = sizeof(local);
        if (::getsockname(fd, static_cast<sockaddr*>(static_cast<void*>(&local)), &length) != 0) {
            return false;
        }
        if (local.ss_family == AF_INET6) {
            id = ntohs(static_cast<sockaddr_in6 const *>(static_cast<void const *>(&local))->sin6_port);
        } else {
            id = ntohs(static_cast<sockaddr_in const *>(static_cast<void const *>(&local))->sin_port);
        }
        return true;
    }

    std::array<std::uint8_t, icmp_header_size + echo_payload_size> make_echo_request(
        PingFamily family, std::uint16_t id, std::uint16_t sequence, bool raw)
    {
        std::array<std::uint8_t, icmp_header_size + echo_payload_size> request{};
        if (family == PingFamily::V6) {
            icmp6_hdr header{};
            header.icmp6_type = ICMP6_ECHO_REQUEST;
            header.icmp6_code = 0;
            header.icmp6_id   = htons(id);
            header.icmp6_seq  = htons(sequence);
            std::memcpy(request.data(), &header, sizeof(header));
        } else {
            icmphdr header{};
            header.type             = ICMP_ECHO;
            header.code             = 0;
            header.un.echo.id       = htons(id);
            header.un.echo.sequence = htons(sequence);
            std::memcpy(request.data(), &header, sizeof(header));
            if (raw) {
                // The kernel computes the checksum for datagram and ICMPv6 sockets.
                std::uint16_t const checksum = htons(icmp_checksum(request));
                std::span<std::uint8_t> const field =
                    std::span{request}.subspan(offsetof(icmphdr, checksum), sizeof(checksum));
                std::memcpy(field.data(), &checksum, sizeof(checksum));
            }
        }
        return request;
    }

    PingResult ping_address(addrinfo const & address, Clock::time_point deadline)
    {
        int fd   = open_socket(address.ai_family, SOCK_DGRAM);
        bool raw = false;
        if (fd < 0 && is_permission_error(errno)) {
            fd  = open_socket(address.ai_family, SOCK_RAW);
            raw = true;
        }
        if (fd < 0) {
            int const error = errno;
            if (is_permission_error(error)) {
                return ping_failure("permission denied");
            }
            return ping_failure(socket_error(error));
        }
        Socket const socket(fd);

        PingFamily const family      = address.ai_family == AF_INET6 ? PingFamily::V6 : PingFamily::V4;
        std::uint16_t const sequence = next_echo_sequence();
        std::uint16_t id             = 0;
        if (raw) {
            // Mix in the sequence so concurrent raw checks differ in id and sequence.
            id = static_cast<std::uint16_t>((::getpid() ^ sequence) & 0xffff);
        }

        auto const request = make_echo_request(family, id, sequence, raw);
        auto const sent_at = Clock::now();
        if (::sendto(socket.get(), request.data(), request.size(), 0, address.ai_addr, address.ai_addrlen) < 0) {
            return ping_failure(socket_error(errno));
        }
        // The ping socket is auto-bound to its echo id on the first send, so the
        // local port is only available from getsockname() afterwards.
        if (!raw && !local_echo_id(socket.get(), id)) {
            return ping_failure(socket_error(errno));
        }

        std::array<std::uint8_t, receive_buffer_size> buffer{};
        while (true) {
            int const remaining = remaining_milliseconds(deadline);
            if (remaining == 0) {
                return ping_failure("timeout");
            }
            pollfd descriptor{.fd = socket.get(), .events = POLLIN, .revents = 0};
            int const ready = ::poll(&descriptor, 1, remaining);
            if (ready < 0) {
                if (errno == EINTR) {
                    continue;
                }
                return ping_failure(socket_error(errno));
            }
            if (ready == 0) {
                return ping_failure("timeout");
            }

            sockaddr_storage source{};
            socklen_t source_length = sizeof(source);
            ssize_t const received  = ::recvfrom(
                socket.get(),
                buffer.data(),
                buffer.size(),
                0,
                static_cast<sockaddr*>(static_cast<void*>(&source)),
                &source_length);
            if (received < 0) {
                if (errno == EINTR) {
                    continue;
                }
                return ping_failure(socket_error(errno));
            }
            auto const received_at   = Clock::now();
            auto const received_size = static_cast<std::size_t>(received);

            std::size_t offset = 0;
            int ttl            = 0;
            if (raw && family == PingFamily::V4) {
                if (received_size < sizeof(iphdr)) {
                    continue;
                }
                iphdr ip{};
                std::memcpy(&ip, buffer.data(), sizeof(ip));
                offset = static_cast<std::size_t>(ip.ihl) * 4;
                if (offset < sizeof(iphdr) || received_size < offset) {
                    continue;
                }
                ttl = ip.ttl;
            }
            std::span<std::uint8_t const> const packet =
                std::span<std::uint8_t const>{buffer}.subspan(offset, received_size - offset);

            if (is_echo_reply(packet, family, id, sequence)) {
                auto const rtt = std::chrono::duration_cast<std::chrono::microseconds>(received_at - sent_at);
                return ping_success(rtt, ttl);
            }
            std::string const error = icmp_error_message(packet, family, id, sequence);
            if (!error.empty()) {
                return ping_failure(error);
            }
        }
    }

} // namespace

PingResult ping_host(std::string const & host, std::chrono::milliseconds timeout)
{
    // One deadline for resolution and every address attempt, so a dual-stack
    // host with one blackholed family cannot cost N x timeout.
    auto const deadline = Clock::now() + timeout;

    addrinfo hints{};
    hints.ai_family    = AF_UNSPEC;
    hints.ai_socktype  = SOCK_DGRAM;
    addrinfo* resolved = nullptr;
    if (::getaddrinfo(host.c_str(), nullptr, &hints, &resolved) != 0 || resolved == nullptr) {
        if (resolved != nullptr) {
            ::freeaddrinfo(resolved);
        }
        return ping_failure("cannot resolve host");
    }
    std::unique_ptr<addrinfo, decltype(&::freeaddrinfo)> const addresses(resolved, &::freeaddrinfo);

    std::string last_error;
    for (addrinfo const * address = addresses.get(); address != nullptr; address = address->ai_next) {
        if (Clock::now() >= deadline) {
            return ping_failure("timeout");
        }
        PingResult const result = ping_address(*address, deadline);
        bool const final = result.reachable || result.error_message == "permission denied" ||
                           result.error_message == "timeout" || result.error_message == "destination unreachable" ||
                           result.error_message == "time exceeded";
        if (final) {
            return result;
        }
        last_error = result.error_message;
    }
    if (last_error.empty()) {
        return ping_failure("timeout");
    }
    return ping_failure(last_error);
}
