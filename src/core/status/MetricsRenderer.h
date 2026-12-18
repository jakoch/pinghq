// Copyright 2025-2026 Jens A. Koch.
// SPDX-License-Identifier: MIT
// This file is part of jakoch/pinghq.

#pragma once

#include <string>

class Storage;

// Renders a Prometheus text-format snapshot of the current service state.
std::string render_metrics(Storage const & storage);
