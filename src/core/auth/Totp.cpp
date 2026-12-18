// Copyright 2026 Jens A. Koch.
// SPDX-License-Identifier: MIT
// This file is part of jakoch/pinghq.

#include "Totp.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <openssl/hmac.h>
#include <openssl/rand.h>

namespace
{

    constexpr std::size_t kSecretBytes = 20; // 160 bits
    constexpr std::uint32_t kModulus   = 1000000;
    constexpr std::size_t kCodeLength  = 6;

    constexpr std::string_view kBase32Alphabet = "ABCDEFGHIJKLMNOPQRSTUVWXYZ234567";

    int base32_value(char raw)
    {
        if (raw >= 'A' && raw <= 'Z') {
            return raw - 'A';
        }
        if (raw >= 'a' && raw <= 'z') {
            return raw - 'a';
        }
        if (raw >= '2' && raw <= '7') {
            return raw - '2' + 26;
        }
        return -1;
    }

    std::optional<std::vector<unsigned char>> base32_decode(std::string_view text)
    {
        std::vector<unsigned char> bytes;
        bytes.reserve(text.size() * 5 / 8);
        std::uint32_t buffer = 0;
        int bits             = 0;
        for (char const raw : text) {
            int const value = base32_value(raw);
            if (value < 0) {
                return std::nullopt;
            }
            buffer = (buffer << 5U) | static_cast<std::uint32_t>(value);
            bits += 5;
            if (bits >= 8) {
                bits -= 8;
                bytes.push_back(static_cast<unsigned char>((buffer >> static_cast<unsigned>(bits)) & 0xFFU));
            }
        }
        if (bytes.empty()) {
            return std::nullopt;
        }
        return bytes;
    }

    std::string base32_encode(std::vector<unsigned char> const & bytes)
    {
        std::string encoded;
        encoded.reserve(((bytes.size() * 8) + 4) / 5);
        std::uint32_t buffer = 0;
        int bits             = 0;
        for (unsigned char const byte : bytes) {
            buffer = (buffer << 8U) | byte;
            bits += 8;
            while (bits >= 5) {
                bits -= 5;
                encoded.push_back(kBase32Alphabet.at((buffer >> static_cast<unsigned>(bits)) & 0x1FU));
            }
        }
        if (bits > 0) {
            encoded.push_back(kBase32Alphabet.at((buffer << static_cast<unsigned>(5 - bits)) & 0x1FU));
        }
        return encoded;
    }

    std::array<unsigned char, 20> hmac_sha1(
        std::vector<unsigned char> const & key, std::array<unsigned char, 8> const & msg)
    {
        std::array<unsigned char, 20> digest{};
        unsigned int length = 0;
        unsigned char const * result =
            HMAC(EVP_sha1(), key.data(), static_cast<int>(key.size()), msg.data(), msg.size(), digest.data(), &length);
        if (result == nullptr || length != digest.size()) {
            throw std::runtime_error("HMAC-SHA1 failed");
        }
        return digest;
    }

    std::string code_for_step(std::vector<unsigned char> const & key, std::int64_t time_step)
    {
        std::array<unsigned char, 8> msg{};
        auto const counter = static_cast<std::uint64_t>(time_step);
        for (std::size_t i = 0; i < msg.size(); ++i) {
            msg.at(msg.size() - 1 - i) = static_cast<unsigned char>((counter >> (8U * i)) & 0xFFU);
        }
        auto const digest          = hmac_sha1(key, msg);
        std::size_t const offset   = digest.at(digest.size() - 1) & 0x0FU;
        std::uint32_t const binary = ((static_cast<std::uint32_t>(digest.at(offset)) & 0x7FU) << 24U) |
                                     (static_cast<std::uint32_t>(digest.at(offset + 1)) << 16U) |
                                     (static_cast<std::uint32_t>(digest.at(offset + 2)) << 8U) |
                                     static_cast<std::uint32_t>(digest.at(offset + 3));
        std::uint32_t const value  = binary % kModulus;
        std::string code(kCodeLength, '0');
        std::uint32_t divisor = 1;
        for (std::size_t i = 0; i < code.size(); ++i) {
            code.at(code.size() - 1 - i) = static_cast<char>('0' + ((value / divisor) % 10U));
            divisor *= 10U;
        }
        return code;
    }

    bool valid_code(std::string_view code)
    {
        return code.size() == kCodeLength && std::ranges::all_of(code, [](char ch) {
                   return ch >= '0' && ch <= '9';
               });
    }

} // namespace

std::string totp_generate_secret()
{
    std::vector<unsigned char> bytes(kSecretBytes);
    if (RAND_bytes(bytes.data(), static_cast<int>(bytes.size())) != 1) {
        throw std::runtime_error("cannot generate TOTP secret");
    }
    return base32_encode(bytes);
}

std::string totp_code(std::string_view base32_secret, std::int64_t time_step)
{
    auto const key = base32_decode(base32_secret);
    if (!key) {
        return {};
    }
    return code_for_step(*key, time_step);
}

std::optional<std::int64_t> totp_match(std::string_view base32_secret, std::string_view code, std::int64_t now_seconds)
{
    if (!valid_code(code)) {
        return std::nullopt;
    }
    auto const key = base32_decode(base32_secret);
    if (!key) {
        return std::nullopt;
    }
    std::int64_t const current = now_seconds / kTotpStepSeconds;
    std::optional<std::int64_t> matched;
    // Check every candidate without an early exit so the timing does not
    // reveal which step (if any) matched. Order: current, -1, +1.
    for (std::int64_t const delta : {std::int64_t{0}, std::int64_t{-1}, std::int64_t{1}}) {
        std::int64_t const candidate = current + delta;
        if (candidate < 0) {
            continue;
        }
        std::string const expected = code_for_step(*key, candidate);
        bool const equal =
            expected.size() == code.size() && CRYPTO_memcmp(expected.data(), code.data(), expected.size()) == 0;
        if (equal && !matched.has_value()) {
            matched = candidate;
        }
    }
    return matched;
}
