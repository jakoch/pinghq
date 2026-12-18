// Copyright 2026 Jens A. Koch.
// SPDX-License-Identifier: MIT
// This file is part of jakoch/pinghq.

#pragma once

#include <functional>
#include <optional>
#include <string>

#include "core/config/Config.h"

// Outcome of one delivery attempt through an AlertTransport.
struct DeliveryResult
{
        bool ok = false;
        std::string error_message;
};

// TLS mode of an SMTP transfer: implicit TLS (smtps) or STARTTLS both require
// an encrypted connection, everything else is plaintext.
enum class TlsMode
{
    None,
    Require
};

// Pure mapping of the SMTP URL and STARTTLS flag onto the TLS mode, exposed for
// tests.
TlsMode smtp_tls_mode(std::string const & smtp_url, bool starttls);

// CA bundle selected by SSL_CERT_FILE: the path when it is non-empty,
// std::nullopt otherwise (libcurl then uses its compiled-in default).
std::optional<std::string> ca_bundle_from_env(std::string const & ssl_cert_file);

// Injectable delivery seam of AlertManager: one function per alert channel.
// Tests provide fakes (so they can never reach the network); native() builds the
// in-process libcurl implementation.
struct AlertTransport
{
        std::function<DeliveryResult(std::string const & url, std::string const & payload, int timeout_seconds)>
            webhook;
        std::function<DeliveryResult(EmailConfig const & email, std::string const & mail, int timeout_seconds)> email;

        static AlertTransport native();
};
