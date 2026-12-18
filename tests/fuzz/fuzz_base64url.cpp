// Copyright 2026 Jens A. Koch.
// SPDX-License-Identifier: MIT
// This file is part of jakoch/pinghq.

// Fuzz target: std::string OidcHelper::base64url_decode(std::string_view)
//
// Decodes the base64url segments of ID tokens and JWK parameters. Invalid
// characters, bad lengths and non-zero trailing bits throw; the target only
// cares that nothing crashes or reads out of bounds.

#include <cstddef>
#include <cstdint>
#include <exception>
#include <string>
#include <string_view>

#include "core/auth/OidcHelper.h"
#include "fuzz_input.h"

extern "C" int LLVMFuzzerTestOneInput(std::uint8_t const * data, std::size_t size)
{
    if (size > pinghq_fuzz::kMaxInputBytes) {
        return 0;
    }
    std::string_view const encoded(reinterpret_cast<char const *>(data), size);
    try {
        (void)OidcHelper::base64url_decode(encoded);
    } catch (std::exception const &) {
        // Malformed encodings are rejected with an exception by design.
    }
    return 0;
}
