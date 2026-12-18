// Copyright 2026 Jens A. Koch.
// SPDX-License-Identifier: MIT
// This file is part of jakoch/pinghq.

// Fuzz target: OidcHelper::validate_id_token(id_token, expected_issuer,
//                                             expected_audience, expected_nonce,
//                                             jwks_json)
//
// Parses the JWT header/payload (base64url + JSON), the JWKS document, and
// verifies the RSA signature and the standard claims. Input layout: the five
// arguments separated by '\n'.

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "core/auth/OidcHelper.h"
#include "fuzz_input.h"

extern "C" int LLVMFuzzerTestOneInput(std::uint8_t const * data, std::size_t size)
{
    if (size > pinghq_fuzz::kMaxInputBytes) {
        return 0;
    }
    std::vector<std::string> const fields = pinghq_fuzz::split_fields(data, size, 5);
    (void)OidcHelper::validate_id_token(fields[0], fields[1], fields[2], fields[3], fields[4]);
    return 0;
}
