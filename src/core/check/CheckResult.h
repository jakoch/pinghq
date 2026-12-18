// Copyright 2025-2026 Jens A. Koch.
// SPDX-License-Identifier: MIT
// This file is part of jakoch/pinghq.

#pragma once

#include <string>

struct CheckResult
{
        bool success      = false;
        int status_code   = 0;
        double latency_ms = 0.0;
        std::string error_message;
};
