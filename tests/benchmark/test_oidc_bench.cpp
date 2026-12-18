// Copyright 2026 Jens A. Koch.
// SPDX-License-Identifier: MIT
// This file is part of jakoch/pinghq.

#include <catch2/benchmark/catch_benchmark.hpp>
#include <catch2/catch_test_macros.hpp>

#include <string>

#include "core/auth/OidcHelper.h"

TEST_CASE("oidc crypto helpers", "[benchmark]")
{
    std::string const verifier(43, 'a');

    BENCHMARK("pkce challenge (sha256 + base64url)")
    {
        return OidcHelper::pkce_challenge(verifier).size();
    };

    std::string const bytes(256, 'b');
    std::string const encoded = OidcHelper::base64url_encode(bytes);
    BENCHMARK("base64url encode 256 bytes")
    {
        return OidcHelper::base64url_encode(bytes).size();
    };
    BENCHMARK("base64url decode 342 chars")
    {
        return OidcHelper::base64url_decode(encoded).size();
    };
}
