// Copyright 2026 Jens A. Koch.
// SPDX-License-Identifier: MIT
// This file is part of jakoch/pinghq.

#pragma once

#include <string>
#include <string_view>
#include <utility>

// Stateless helpers for the OIDC authorization-code-with-PKCE flow. All
// randomness comes from the OS CSPRNG; token/JWKS retrieval uses mongoose and
// JWT verification uses OpenSSL. No provider-specific code lives here.
class OidcHelper
{
    public:
        struct IdTokenValidation
        {
                bool valid = false;
                std::string error;
                std::string subject;
                std::string issuer;
        };

        struct TokenResponse
        {
                std::string access_token;
                std::string id_token;
                std::string refresh_token;
                int expires_in = 0;
                std::string error;
        };

        struct Discovery
        {
                std::string issuer;
                std::string authorization_endpoint;
                std::string token_endpoint;
                std::string jwks_uri;
        };

        static std::string base64url_encode(std::string_view bytes);
        static std::string base64url_decode(std::string_view encoded);

        static std::string pkce_challenge(std::string_view verifier);
        // Returns {code_verifier, code_challenge} (RFC 7636, S256).
        static std::pair<std::string, std::string> generate_pkce();
        static std::string generate_state();
        static std::string generate_nonce();

        // Blocking HTTP GET; returns the response body, throws on transport or
        // non-2xx responses. Used for discovery documents and JWKS endpoints.
        static std::string http_get(std::string_view url);

        static Discovery fetch_discovery(std::string_view issuer);
        static TokenResponse exchange_code(
            std::string_view token_endpoint,
            std::string_view client_id,
            std::string_view client_secret,
            std::string_view redirect_uri,
            std::string_view code,
            std::string_view code_verifier);

        // Verifies the RS256 signature against `jwks_json` and validates iss,
        // aud, exp, iat and nonce. `jwks_json` is supplied by the caller so the
        // JWK set can be cached and tests can use a local key.
        static IdTokenValidation validate_id_token(
            std::string_view id_token,
            std::string_view expected_issuer,
            std::string_view expected_audience,
            std::string_view expected_nonce,
            std::string_view jwks_json);
};
