// Copyright 2026 Jens A. Koch.
// SPDX-License-Identifier: MIT
// This file is part of jakoch/pinghq.

#include <catch2/catch_test_macros.hpp>

#include <cstdint>
#include <set>
#include <string>

#include "core/auth/Totp.h"

namespace
{

    // RFC 6238 test secret: ASCII "12345678901234567890", base32 encoded.
    constexpr std::string_view kRfcSecret = "GEZDGNBVGY3TQOJQGEZDGNBVGY3TQOJQ";

} // namespace

TEST_CASE("totp matches RFC 6238 SHA-1 vectors")
{
    // 6-digit (last six of the RFC's 8-digit) values at the RFC timestamps.
    CHECK((totp_code(kRfcSecret, 1)) == ("287082"));         // t=59
    CHECK((totp_code(kRfcSecret, 37037036)) == ("081804"));  // t=1111111109
    CHECK((totp_code(kRfcSecret, 37037037)) == ("050471"));  // t=1111111111
    CHECK((totp_code(kRfcSecret, 41152263)) == ("005924"));  // t=1234567890
    CHECK((totp_code(kRfcSecret, 66666666)) == ("279037"));  // t=2000000000
    CHECK((totp_code(kRfcSecret, 666666666)) == ("353130")); // t=20000000000
    // Base32 decoding is case-insensitive.
    CHECK((totp_code("gezdgnbvgy3tqojqgezdgnbvgy3tqojq", 1)) == ("287082"));
}

TEST_CASE("totp match accepts one step of skew and rejects more")
{
    constexpr std::int64_t kStep = 100;
    std::int64_t const now       = kStep * kTotpStepSeconds;
    CHECK((totp_match(kRfcSecret, totp_code(kRfcSecret, kStep), now)) == (kStep));
    CHECK((totp_match(kRfcSecret, totp_code(kRfcSecret, kStep - 1), now)) == (kStep - 1));
    CHECK((totp_match(kRfcSecret, totp_code(kRfcSecret, kStep + 1), now)) == (kStep + 1));
    CHECK_FALSE(totp_match(kRfcSecret, totp_code(kRfcSecret, kStep - 2), now).has_value());
    CHECK_FALSE(totp_match(kRfcSecret, totp_code(kRfcSecret, kStep + 2), now).has_value());
}

TEST_CASE("totp match rejects malformed codes and secrets")
{
    constexpr std::int64_t kStep = 7;
    std::int64_t const now       = kStep * kTotpStepSeconds;
    std::string const valid      = totp_code(kRfcSecret, kStep);
    REQUIRE((valid.size()) == (6));

    CHECK_FALSE(totp_match(kRfcSecret, "", now).has_value());
    CHECK_FALSE(totp_match(kRfcSecret, "12345", now).has_value());
    CHECK_FALSE(totp_match(kRfcSecret, valid + "0", now).has_value());
    CHECK_FALSE(totp_match(kRfcSecret, "abcdef", now).has_value());
    CHECK_FALSE(totp_match(kRfcSecret, "12 456", now).has_value());
    // Characters outside the base32 alphabet make the secret unusable.
    CHECK_FALSE(totp_match("NOT-BASE32!", valid, now).has_value());
    CHECK_FALSE(totp_match("", valid, now).has_value());
}

TEST_CASE("totp secrets are random 160-bit base32 values")
{
    std::string const first  = totp_generate_secret();
    std::string const second = totp_generate_secret();
    CHECK((first.size()) == (32));
    CHECK((second.size()) == (32));
    CHECK((first) != (second));
    std::set<char> const alphabet = {'A', 'B', 'C', 'D', 'E', 'F', 'G', 'H', 'I', 'J', 'K', 'L', 'M', 'N', 'O', 'P',
                                     'Q', 'R', 'S', 'T', 'U', 'V', 'W', 'X', 'Y', 'Z', '2', '3', '4', '5', '6', '7'};
    for (char const ch : first) {
        CHECK(alphabet.contains(ch));
    }
    // Encode/decode round-trip: a code for the generated secret matches it.
    constexpr std::int64_t kStep = 42;
    auto const matched           = totp_match(first, totp_code(first, kStep), kStep * kTotpStepSeconds);
    REQUIRE(matched.has_value());
    CHECK((*matched) == (kStep));
}
