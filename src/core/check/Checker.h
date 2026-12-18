// Copyright 2025-2026 Jens A. Koch.
// SPDX-License-Identifier: MIT
// This file is part of jakoch/pinghq.

#pragma once

#include <string>

#include "core/check/CheckResult.h"
#include "core/config/Service.h"

CheckResult check_http(Service const & service);
CheckResult check_tcp(Service const & service);
CheckResult check_icmp(Service const & service);
CheckResult check_custom(Service const & service);
CheckResult run_check(Service const & service);
