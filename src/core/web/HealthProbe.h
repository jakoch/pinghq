// Copyright 2026 Jens A. Koch.
// SPDX-License-Identifier: MIT
// This file is part of jakoch/pinghq.

#pragma once

#include <chrono>
#include <string>

// Probes `url` with a single HTTP GET and returns true when the answer is a 2xx
// status within `timeout`, false on any other status, connection error or
// timeout. The container healthcheck talks to the local web server, so only
// plain HTTP is exercised here: an https:// URL is accepted by the argument
// parser but needs a TLS-enabled mongoose build and is not used by the default
// deployment (http://127.0.0.1:8080/api/status).
bool probe_http_ok(std::string const & url, std::chrono::milliseconds timeout);
