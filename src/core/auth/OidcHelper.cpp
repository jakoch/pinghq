// Copyright 2026 Jens A. Koch.
// SPDX-License-Identifier: MIT
// This file is part of jakoch/pinghq.

#include "OidcHelper.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <fstream>
#include <ios>
#include <iterator>
#include <limits>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#ifdef _WIN32
// clang-format off
    // windows.h must be included before bcrypt.h (it defines NTSTATUS etc.).
    #include <windows.h>

    #include <bcrypt.h>
// clang-format on
#endif

#include <mongoose.h>
#include <openssl/core_names.h>
#include <openssl/evp.h>
#include <openssl/params.h>
#include <simdjson.h>

namespace
{

    using simdjson::ondemand::array;
    using simdjson::ondemand::object;
    using simdjson::ondemand::value;

    constexpr std::string_view kAlphabet = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
    constexpr int kClockSkewSeconds      = 60;

    std::vector<unsigned char> random_bytes(std::size_t count)
    {
        std::vector<unsigned char> bytes(count);
#ifdef _WIN32
        if (!BCRYPT_SUCCESS(BCryptGenRandom(
                nullptr, bytes.data(), static_cast<ULONG>(bytes.size()), BCRYPT_USE_SYSTEM_PREFERRED_RNG))) {
            throw std::runtime_error("BCryptGenRandom failed");
        }
#else
        std::ifstream urandom("/dev/urandom", std::ios::binary);
        if (!urandom) {
            throw std::runtime_error("cannot open /dev/urandom");
        }
        std::string tmp(bytes.size(), '\0');
        urandom.read(tmp.data(), static_cast<std::streamsize>(tmp.size()));
        if (!urandom) {
            throw std::runtime_error("cannot read /dev/urandom");
        }
        if (!tmp.empty()) {
            std::memcpy(bytes.data(), tmp.data(), tmp.size());
        }
#endif
        return bytes;
    }

    std::string bytes_to_string(std::vector<unsigned char> const & bytes)
    {
        std::string out(bytes.size(), '\0');
        if (!bytes.empty()) {
            std::memcpy(out.data(), bytes.data(), bytes.size());
        }
        return out;
    }

    std::string sha256_bytes(std::string_view input)
    {
        EVP_MD_CTX* ctx = EVP_MD_CTX_new();
        if (ctx == nullptr) {
            throw std::runtime_error("cannot allocate SHA-256 context");
        }
        std::array<unsigned char, EVP_MAX_MD_SIZE> hash{};
        unsigned int length = 0;
        bool const ok       = EVP_DigestInit_ex(ctx, EVP_sha256(), nullptr) == 1 &&
                              EVP_DigestUpdate(ctx, input.data(), input.size()) == 1 &&
                              EVP_DigestFinal_ex(ctx, hash.data(), &length) == 1;
        EVP_MD_CTX_free(ctx);
        if (!ok) {
            throw std::runtime_error("SHA-256 computation failed");
        }
        std::string digest(length, '\0');
        if (length != 0) {
            std::memcpy(digest.data(), hash.data(), length);
        }
        return digest;
    }

    std::string urlencode(std::string_view input)
    {
        std::string result;
        result.reserve(input.size());
        for (char const raw : input) {
            auto const ch = static_cast<unsigned char>(raw);
            if ((ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') || ch == '-' ||
                ch == '_' || ch == '.' || ch == '~') {
                result.push_back(static_cast<char>(ch));
            } else {
                constexpr std::string_view digits = "0123456789ABCDEF";
                result.push_back('%');
                result.push_back(digits.at(ch >> 4));
                result.push_back(digits.at(ch & 0x0FU));
            }
        }
        return result;
    }

    int base64url_value(char ch)
    {
        if (ch >= 'A' && ch <= 'Z') {
            return ch - 'A';
        }
        if (ch >= 'a' && ch <= 'z') {
            return ch - 'a' + 26;
        }
        if (ch >= '0' && ch <= '9') {
            return ch - '0' + 52;
        }
        if (ch == '-') {
            return 62;
        }
        if (ch == '_') {
            return 63;
        }
        return -1;
    }

    std::string_view json_string(value& field, std::string_view fallback = {})
    {
        std::string_view text;
        if (field.get_string().get(text) == simdjson::SUCCESS) {
            return text;
        }
        return fallback;
    }

    std::string object_string(object& obj, std::string_view key)
    {
        value field;
        if (obj.find_field_unordered(key).get(field) != simdjson::SUCCESS) {
            return {};
        }
        return std::string(json_string(field));
    }

    EVP_PKEY* rsa_public_key(std::string_view modulus, std::string_view exponent)
    {
        std::string decoded_n;
        std::string decoded_e;
        try {
            decoded_n = OidcHelper::base64url_decode(modulus);
            decoded_e = OidcHelper::base64url_decode(exponent);
        } catch (std::exception const &) {
            // A malformed JWK is a validation failure, never an exception.
            return nullptr;
        }
        if (decoded_n.empty() || decoded_e.empty()) {
            return nullptr;
        }
        // JWK integers are big-endian; OpenSSL 3's OSSL_PARAM_BN uses native
        // (little-endian on x86) representation.
        std::vector<unsigned char> n(decoded_n.begin(), decoded_n.end());
        std::vector<unsigned char> e(decoded_e.begin(), decoded_e.end());
        std::ranges::reverse(n);
        std::ranges::reverse(e);
        std::array<OSSL_PARAM, 3> params{};
        params.at(0) = OSSL_PARAM_construct_BN(OSSL_PKEY_PARAM_RSA_N, n.data(), n.size());
        params.at(1) = OSSL_PARAM_construct_BN(OSSL_PKEY_PARAM_RSA_E, e.data(), e.size());
        params.at(2) = OSSL_PARAM_construct_end();

        EVP_PKEY_CTX* ctx = EVP_PKEY_CTX_new_from_name(nullptr, "RSA", nullptr);
        if (ctx == nullptr || EVP_PKEY_fromdata_init(ctx) != 1) {
            EVP_PKEY_CTX_free(ctx);
            return nullptr;
        }
        EVP_PKEY* key = nullptr;
        if (EVP_PKEY_fromdata(ctx, &key, EVP_PKEY_PUBLIC_KEY, params.data()) != 1) {
            key = nullptr;
        }
        EVP_PKEY_CTX_free(ctx);
        return key;
    }

    std::string load_ca_bundle()
    {
        if (char const * configured = std::getenv("SSL_CERT_FILE"); configured != nullptr && *configured != '\0') {
            std::ifstream file(configured, std::ios::binary);
            if (file) {
                return {std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
            }
        }
        // Common system locations; verification is mandatory for HTTPS OIDC.
        for (char const * path : {"/etc/ssl/certs/ca-certificates.crt", "/etc/pki/tls/certs/ca-bundle.crt"}) {
            std::ifstream file(path, std::ios::binary);
            if (file) {
                return {std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
            }
        }
        throw std::runtime_error("no CA bundle available for OIDC TLS; set SSL_CERT_FILE");
    }

    struct HttpContext
    {
            std::string request;
            std::string host;
            std::string ca;
            bool tls   = false;
            int status = 0;
            std::string body;
            bool done   = false;
            bool failed = false;
    };

    void http_event(struct mg_connection* c, int ev, void* ev_data)
    {
        auto* ctx = static_cast<HttpContext*>(c->fn_data);
        if (ctx == nullptr) {
            return;
        }
        if (ev == MG_EV_CONNECT) {
            if (ctx->tls) {
                struct mg_tls_opts options = {};
                options.ca                 = mg_str_n(ctx->ca.data(), ctx->ca.size());
                options.name               = mg_str_n(ctx->host.data(), ctx->host.size());
                mg_tls_init(c, &options);
            }
            mg_send(c, ctx->request.data(), ctx->request.size());
        } else if (ev == MG_EV_HTTP_MSG) {
            auto* message = static_cast<struct mg_http_message*>(ev_data);
            ctx->status   = mg_http_status(message);
            ctx->body.assign(message->body.buf, message->body.len);
            ctx->done = true;
        } else if (ev == MG_EV_ERROR || ev == MG_EV_CLOSE) {
            ctx->done   = true;
            ctx->failed = ctx->status == 0;
        }
    }

    std::string http_request(
        std::string_view url, std::string_view method, std::string_view content_type, std::string_view body)
    {
        std::string const address(url);
        struct mg_mgr mgr{};
        mg_mgr_init(&mgr);
        HttpContext ctx;
        auto const host_str = mg_url_host(address.c_str());
        std::string const host(host_str.buf, host_str.len);
        std::string const uri(mg_url_uri(address.c_str()));
        ctx.host = host;
        ctx.tls  = mg_url_is_ssl(address.c_str());
        if (ctx.tls) {
            ctx.ca = load_ca_bundle();
        }
        ctx.request = std::string(method) + " " + uri + " HTTP/1.1\r\nHost: " + host +
                      "\r\nConnection: close\r\nUser-Agent: pinghq-oidc\r\n";
        if (!content_type.empty()) {
            ctx.request += "Content-Type: " + std::string(content_type) + "\r\n";
        }
        ctx.request += "Content-Length: " + std::to_string(body.size()) + "\r\n\r\n";
        ctx.request += body;

        if (mg_http_connect(&mgr, address.c_str(), &http_event, &ctx) == nullptr) {
            mg_mgr_free(&mgr);
            throw std::runtime_error("cannot connect to " + address);
        }
        auto const deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
        while (!ctx.done && std::chrono::steady_clock::now() < deadline) {
            mg_mgr_poll(&mgr, 50);
        }
        mg_mgr_free(&mgr);
        if (!ctx.done || ctx.failed || ctx.status < 200 || ctx.status >= 300) {
            throw std::runtime_error("HTTP request to " + address + " failed");
        }
        return ctx.body;
    }

} // namespace

std::string OidcHelper::base64url_encode(std::string_view bytes)
{
    std::string encoded;
    encoded.reserve(((bytes.size() * 4U) + 2U) / 3U);
    std::size_t i = 0;
    for (; i + 3U <= bytes.size(); i += 3U) {
        std::uint32_t const value = (static_cast<std::uint32_t>(static_cast<unsigned char>(bytes.at(i))) << 16) |
                                    (static_cast<std::uint32_t>(static_cast<unsigned char>(bytes.at(i + 1))) << 8) |
                                    static_cast<std::uint32_t>(static_cast<unsigned char>(bytes.at(i + 2)));
        encoded.push_back(kAlphabet.at((value >> 18U) & 0x3FU));
        encoded.push_back(kAlphabet.at((value >> 12U) & 0x3FU));
        encoded.push_back(kAlphabet.at((value >> 6U) & 0x3FU));
        encoded.push_back(kAlphabet.at(value & 0x3FU));
    }
    if (i < bytes.size()) {
        std::uint32_t value = static_cast<std::uint32_t>(static_cast<unsigned char>(bytes.at(i))) << 16U;
        if (i + 1U < bytes.size()) {
            value |= static_cast<std::uint32_t>(static_cast<unsigned char>(bytes.at(i + 1))) << 8U;
        }
        encoded.push_back(kAlphabet.at((value >> 18U) & 0x3FU));
        encoded.push_back(kAlphabet.at((value >> 12U) & 0x3FU));
        if (i + 1U < bytes.size()) {
            encoded.push_back(kAlphabet.at((value >> 6U) & 0x3FU));
        }
    }
    return encoded;
}

std::string OidcHelper::base64url_decode(std::string_view encoded)
{
    std::string decoded;
    decoded.reserve((encoded.size() * 3U) / 4U);
    std::uint32_t buffer = 0;
    int bits             = 0;
    for (char const ch : encoded) {
        if (ch == '=') {
            break;
        }
        int const value = base64url_value(ch);
        if (value < 0) {
            throw std::runtime_error("invalid base64url character");
        }
        buffer = (buffer << 6U) | static_cast<std::uint32_t>(value);
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            decoded.push_back(static_cast<char>((buffer >> bits) & 0xFFU));
        }
    }
    // Unpadded base64url leaves 0, 2 or 4 bits; the trailing bits must be zero.
    if (bits >= 6 || (bits != 0 && (buffer & 0x03U) != 0)) {
        throw std::runtime_error("invalid base64url length");
    }
    return decoded;
}

std::string OidcHelper::pkce_challenge(std::string_view verifier)
{
    return base64url_encode(sha256_bytes(verifier));
}

std::pair<std::string, std::string> OidcHelper::generate_pkce()
{
    auto const bytes           = random_bytes(32);
    std::string const verifier = base64url_encode(bytes_to_string(bytes));
    return {verifier, pkce_challenge(verifier)};
}

std::string OidcHelper::generate_state()
{
    auto const bytes = random_bytes(32);
    return base64url_encode(bytes_to_string(bytes));
}

std::string OidcHelper::generate_nonce()
{
    return generate_state();
}

std::string OidcHelper::http_get(std::string_view url)
{
    return http_request(url, "GET", {}, {});
}

OidcHelper::Discovery OidcHelper::fetch_discovery(std::string_view issuer)
{
    std::string const url  = std::string(issuer) + "/.well-known/openid-configuration";
    std::string const body = http_get(url);

    simdjson::ondemand::parser parser;
    simdjson::padded_string const padded(body);
    simdjson::ondemand::document document;
    if (parser.iterate(padded).get(document) != simdjson::SUCCESS) {
        throw std::runtime_error("malformed OIDC discovery document");
    }
    object obj;
    if (document.get_object().get(obj) != simdjson::SUCCESS) {
        throw std::runtime_error("OIDC discovery document is not an object");
    }
    Discovery result;
    result.issuer                 = object_string(obj, "issuer");
    result.authorization_endpoint = object_string(obj, "authorization_endpoint");
    result.token_endpoint         = object_string(obj, "token_endpoint");
    result.jwks_uri               = object_string(obj, "jwks_uri");
    if (result.authorization_endpoint.empty() || result.token_endpoint.empty() || result.jwks_uri.empty()) {
        throw std::runtime_error("OIDC discovery document is incomplete");
    }
    return result;
}

OidcHelper::TokenResponse OidcHelper::exchange_code(
    std::string_view token_endpoint,
    std::string_view client_id,
    std::string_view client_secret,
    std::string_view redirect_uri,
    std::string_view code,
    std::string_view code_verifier)
{
    std::string const body = "grant_type=authorization_code&code=" + urlencode(code) +
                             "&redirect_uri=" + urlencode(redirect_uri) + "&client_id=" + urlencode(client_id) +
                             "&client_secret=" + urlencode(client_secret) +
                             "&code_verifier=" + urlencode(code_verifier);

    TokenResponse result;
    std::string const reply = http_request(token_endpoint, "POST", "application/x-www-form-urlencoded", body);

    simdjson::ondemand::parser parser;
    simdjson::padded_string const padded(reply);
    simdjson::ondemand::document document;
    if (parser.iterate(padded).get(document) != simdjson::SUCCESS) {
        result.error = "malformed token response";
        return result;
    }
    object obj;
    if (document.get_object().get(obj) != simdjson::SUCCESS) {
        result.error = "token response is not an object";
        return result;
    }
    std::string const error = object_string(obj, "error");
    if (!error.empty()) {
        result.error = error;
        return result;
    }
    result.access_token  = object_string(obj, "access_token");
    result.id_token      = object_string(obj, "id_token");
    result.refresh_token = object_string(obj, "refresh_token");
    value expires;
    std::int64_t seconds = 0;
    if (obj.find_field_unordered("expires_in").get(expires) == simdjson::SUCCESS &&
        expires.get_int64().get(seconds) == simdjson::SUCCESS) {
        if (seconds > 0 && seconds <= std::numeric_limits<int>::max()) {
            result.expires_in = static_cast<int>(seconds);
        }
    }
    if (result.id_token.empty()) {
        result.error = "token response has no id_token";
    }
    return result;
}

OidcHelper::IdTokenValidation OidcHelper::validate_id_token(
    std::string_view id_token,
    std::string_view expected_issuer,
    std::string_view expected_audience,
    std::string_view expected_nonce,
    std::string_view jwks_json)
{
    IdTokenValidation result;
    auto const fail_validation = [&result](std::string_view message) {
        result.error = std::string(message);
        return result;
    };

    std::size_t const first  = id_token.find('.');
    std::size_t const second = first == std::string_view::npos ? first : id_token.find('.', first + 1);
    if (first == std::string_view::npos || second == std::string_view::npos || second + 1 >= id_token.size() ||
        id_token.find('.', second + 1) != std::string_view::npos) {
        return fail_validation("malformed ID token");
    }

    std::string header;
    std::string payload;
    std::string signature;
    try {
        header    = base64url_decode(id_token.substr(0, first));
        payload   = base64url_decode(id_token.substr(first + 1, second - first - 1));
        signature = base64url_decode(id_token.substr(second + 1));
    } catch (std::exception const &) {
        return fail_validation("invalid ID token encoding");
    }

    simdjson::ondemand::parser parser;
    simdjson::padded_string const padded_header(header);
    simdjson::ondemand::document header_document;
    if (parser.iterate(padded_header).get(header_document) != simdjson::SUCCESS) {
        return fail_validation("malformed ID token header");
    }
    object header_obj;
    if (header_document.get_object().get(header_obj) != simdjson::SUCCESS ||
        object_string(header_obj, "alg") != "RS256") {
        return fail_validation("unsupported ID token algorithm");
    }
    std::string const key_id = object_string(header_obj, "kid");

    simdjson::padded_string const padded_jwks(jwks_json);
    simdjson::ondemand::document jwks_document;
    if (parser.iterate(padded_jwks).get(jwks_document) != simdjson::SUCCESS) {
        return fail_validation("malformed JWKS document");
    }
    object jwks_obj;
    if (jwks_document.get_object().get(jwks_obj) != simdjson::SUCCESS) {
        return fail_validation("malformed JWKS document");
    }
    array keys;
    if (jwks_obj.find_field_unordered("keys").get(keys) != simdjson::SUCCESS) {
        return fail_validation("JWKS has no keys");
    }
    std::string const signed_input(id_token.substr(0, second));
    bool signature_ok = false;
    bool key_found    = false;
    // Keys rotate and kid-less tokens exist, so every candidate is tried
    // until one verifies; the JWK set itself is trusted TLS-fetched input.
    for (auto item : keys) {
        object jwk;
        if (item.get_object().get(jwk) != simdjson::SUCCESS || object_string(jwk, "kty") != "RSA") {
            continue;
        }
        std::string const algorithm = object_string(jwk, "alg");
        if (!algorithm.empty() && algorithm != "RS256") {
            continue;
        }
        if (!key_id.empty() && object_string(jwk, "kid") != key_id) {
            continue;
        }
        EVP_PKEY* key = rsa_public_key(object_string(jwk, "n"), object_string(jwk, "e"));
        if (key == nullptr) {
            continue;
        }
        key_found              = true;
        EVP_MD_CTX* verify_ctx = EVP_MD_CTX_new();
        std::vector<unsigned char> const sig(signature.begin(), signature.end());
        signature_ok = verify_ctx != nullptr &&
                       EVP_DigestVerifyInit(verify_ctx, nullptr, EVP_sha256(), nullptr, key) == 1 &&
                       EVP_DigestVerifyUpdate(verify_ctx, signed_input.data(), signed_input.size()) == 1 &&
                       EVP_DigestVerifyFinal(verify_ctx, sig.data(), sig.size()) == 1;
        EVP_MD_CTX_free(verify_ctx);
        EVP_PKEY_free(key);
        if (signature_ok) {
            break;
        }
    }
    if (!key_found) {
        return fail_validation("no matching RSA key in JWKS");
    }
    if (!signature_ok) {
        return fail_validation("ID token signature verification failed");
    }

    simdjson::padded_string const padded_payload(payload);
    simdjson::ondemand::document payload_document;
    if (parser.iterate(padded_payload).get(payload_document) != simdjson::SUCCESS) {
        return fail_validation("malformed ID token payload");
    }
    object claims;
    if (payload_document.get_object().get(claims) != simdjson::SUCCESS) {
        return fail_validation("malformed ID token payload");
    }
    result.issuer  = object_string(claims, "iss");
    result.subject = object_string(claims, "sub");
    if (result.issuer != expected_issuer) {
        return fail_validation("ID token issuer mismatch");
    }
    if (result.subject.empty()) {
        return fail_validation("ID token has no subject");
    }

    bool audience_ok = false;
    value audience;
    if (claims.find_field_unordered("aud").get(audience) == simdjson::SUCCESS) {
        std::string_view const single = json_string(audience);
        if (single == expected_audience) {
            audience_ok = true;
        } else {
            array audiences;
            if (audience.get(audiences) == simdjson::SUCCESS) {
                for (auto item : audiences) {
                    value aud_value;
                    if (item.get(aud_value) == simdjson::SUCCESS && json_string(aud_value) == expected_audience) {
                        audience_ok = true;
                    }
                }
            }
        }
    }
    if (!audience_ok) {
        return fail_validation("ID token audience mismatch");
    }

    auto const now =
        std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
    std::int64_t expiry = 0;
    std::int64_t issued = 0;
    value exp;
    value iat;
    if (claims.find_field_unordered("exp").get(exp) != simdjson::SUCCESS ||
        exp.get_int64().get(expiry) != simdjson::SUCCESS ||
        claims.find_field_unordered("iat").get(iat) != simdjson::SUCCESS ||
        iat.get_int64().get(issued) != simdjson::SUCCESS) {
        return fail_validation("ID token has invalid time claims");
    }
    if (expiry + kClockSkewSeconds <= now || issued - kClockSkewSeconds > now) {
        return fail_validation("ID token expired or not yet valid");
    }
    if (object_string(claims, "nonce") != expected_nonce || expected_nonce.empty()) {
        return fail_validation("ID token nonce mismatch");
    }

    result.valid = true;
    result.error.clear();
    return result;
}
