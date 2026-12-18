// Copyright 2026 Jens A. Koch.
// SPDX-License-Identifier: MIT
// This file is part of jakoch/pinghq.

#pragma once

#include <string>
#include <unordered_map>
#include <vector>

#include "core/alert/AlertManager.h"
#include "core/config/Config.h"
#include "core/storage/Storage.h"

// Compares one storage snapshot against the remembered alert states and
// returns one event per enabled state transition. The caller owns the state
// map; new ids are seeded without an event and unchanged states are silent.
std::vector<AlertEvent> detect_transitions(
    Storage const & storage, std::unordered_map<std::string, std::string>& last_state, AlertConfig const & config);
