// Copyright 2026 Jens A. Koch.
// SPDX-License-Identifier: MIT
// This file is part of jakoch/pinghq.

#pragma once

#include <string_view>

// True when the password (compared case-insensitively) is a known common
// password that could still pass the application's length policy.
bool is_common_password(std::string_view password);
