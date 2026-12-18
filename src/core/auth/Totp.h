// Copyright 2026 Jens A. Koch.
// SPDX-License-Identifier: MIT
// This file is part of jakoch/pinghq.

#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

// RFC 6238 TOTP with a 30 s step and 6 digits (HMAC-SHA1), the parameters
// every authenticator app supports. Secrets are base32 (A-Z, 2-7).
constexpr std::int64_t kTotpStepSeconds = 30;

// 160-bit random secret, base32 encoded without padding (32 characters).
std::string totp_generate_secret();

// Six-digit code for one time step. Empty when the secret is not valid base32.
std::string totp_code(std::string_view base32_secret, std::int64_t time_step);

// Returns the matched step when `code` is valid for the step at `now_seconds`
// or one step before/after it (clock skew), otherwise nullopt. The caller owns
// replay protection: it must refuse a returned step it has already accepted.
std::optional<std::int64_t> totp_match(std::string_view base32_secret, std::string_view code, std::int64_t now_seconds);
