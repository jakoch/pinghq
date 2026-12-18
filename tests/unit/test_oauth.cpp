// Copyright 2026 Jens A. Koch.
// SPDX-License-Identifier: MIT
// This file is part of jakoch/pinghq.

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <memory>
#include <mutex>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include <argon2.h>
#include <mongoose.h>
#include <openssl/bn.h>
#include <openssl/core_names.h>
#include <openssl/evp.h>
#include <openssl/rsa.h>

#include "core/auth/AuthManager.h"
#include "core/auth/OidcHelper.h"
#include "core/config/Config.h"
#include "core/db/SqliteDb.h"
#include "core/storage/Storage.h"
#include "core/web/WebServer.h"
#include "http_client.h"
#include "test_util.h"

namespace
{

    std::filesystem::path write_temp_config(std::string_view json)
    {
        static std::uint64_t counter = 0;
        auto const ticks             = std::chrono::steady_clock::now().time_since_epoch().count();
        auto const id                = counter++;
        auto path = std::filesystem::temp_directory_path() /
                    ("pinghq_oauth_config_" + std::to_string(ticks) + "_" + std::to_string(id) + ".json");

        std::ofstream out(path, std::ios::binary);
        if (!out) {
            throw std::runtime_error("cannot create temp config file: " + path.string());
        }
        out.write(json.data(), static_cast<std::streamsize>(json.size()));
        out.close();
        if (!out) {
            throw std::runtime_error("cannot write temp config file: " + path.string());
        }
        return path;
    }

    void setup_schema(SqliteDb& db)
    {
        db.exec(
            "CREATE TABLE admin (id INTEGER PRIMARY KEY CHECK (id=1), "
            "password_hash TEXT NOT NULL, must_change_password INTEGER NOT NULL "
            "DEFAULT 1, created_at TEXT NOT NULL)");
        db.exec(
            "CREATE TABLE sessions (token TEXT PRIMARY KEY, csrf_token TEXT NOT "
            "NULL, created_at TEXT NOT NULL, expires_at TEXT NOT NULL)");
    }

} // namespace

TEST_CASE("oauth config parses oidc providers")
{
    std::string const json =
        R"({"auth":{"oidc_providers":[{"name":"google","issuer":"https://accounts.google.com","client_id":"id","client_secret":"secret","scopes":["openid","email"],"button_text":"Google","button_color":"#4285F4"}]},"services":[]})";
    Config const cfg = load_config(write_temp_config(json));
    REQUIRE((cfg.auth.oidc_providers.size()) == (1));
    CHECK((cfg.auth.oidc_providers[0].name) == ("google"));
    CHECK((cfg.auth.oidc_providers[0].issuer) == ("https://accounts.google.com"));
    CHECK((cfg.auth.oidc_providers[0].client_id) == ("id"));
    CHECK((cfg.auth.oidc_providers[0].client_secret) == ("secret"));
    REQUIRE((cfg.auth.oidc_providers[0].scopes.size()) == (2));
    CHECK((cfg.auth.oidc_providers[0].scopes[0]) == ("openid"));
    CHECK((cfg.auth.oidc_providers[0].scopes[1]) == ("email"));
    CHECK((cfg.auth.oidc_providers[0].button_text) == ("Google"));
    CHECK((cfg.auth.oidc_providers[0].button_color) == ("#4285F4"));
}

TEST_CASE("oauth config rejects a non-hex button color")
{
    std::string const json =
        R"({"auth":{"oidc_providers":[{"name":"google","issuer":"https://accounts.google.com","client_id":"id","client_secret":"secret","button_color":"red"}]},"services":[]})";
    CHECK_THROWS(load_config(write_temp_config(json)));
}

TEST_CASE("oauth config parses github provider")
{
    std::string const json =
        R"({"auth":{"github_provider":{"client_id":"id","client_secret":"secret"}},"services":[]})";
    Config const cfg = load_config(write_temp_config(json));
    REQUIRE(cfg.auth.github_provider.has_value());
    CHECK((cfg.auth.github_provider->client_id) == ("id"));
    CHECK((cfg.auth.github_provider->client_secret) == ("secret"));
}

TEST_CASE("oauth config parses external_base_url and trusted_proxies")
{
    std::string const json =
        R"({"auth":{"external_base_url":"https://status.example.com","trusted_proxies":["10.0.0.0/8"]},"services":[]})";
    Config const cfg = load_config(write_temp_config(json));
    CHECK((cfg.auth.external_base_url) == ("https://status.example.com"));
    REQUIRE((cfg.auth.trusted_proxies.size()) == (1));
    CHECK((cfg.auth.trusted_proxies[0]) == ("10.0.0.0/8"));
}

TEST_CASE("oauth config applies default scopes for oidc providers")
{
    std::string const json =
        R"({"auth":{"oidc_providers":[{"name":"google","issuer":"https://accounts.google.com","client_id":"id","client_secret":"secret"}]},"services":[]})";
    Config const cfg = load_config(write_temp_config(json));
    REQUIRE((cfg.auth.oidc_providers.size()) == (1));
    REQUIRE((cfg.auth.oidc_providers[0].scopes.size()) == (3));
    CHECK((cfg.auth.oidc_providers[0].scopes[0]) == ("openid"));
    CHECK((cfg.auth.oidc_providers[0].scopes[1]) == ("email"));
    CHECK((cfg.auth.oidc_providers[0].scopes[2]) == ("profile"));
}

TEST_CASE("oauth config rejects oidc providers with missing required fields")
{
    SECTION("missing issuer")
    {
        std::string const json =
            R"({"auth":{"oidc_providers":[{"name":"google","client_id":"id","client_secret":"secret"}]},"services":[]})";
        CHECK_THROWS_AS(load_config(write_temp_config(json)), ConfigError);
    }
    SECTION("missing client_id")
    {
        std::string const json =
            R"({"auth":{"oidc_providers":[{"name":"google","issuer":"https://accounts.google.com","client_secret":"secret"}]},"services":[]})";
        CHECK_THROWS_AS(load_config(write_temp_config(json)), ConfigError);
    }
    SECTION("missing client_secret")
    {
        std::string const json =
            R"({"auth":{"oidc_providers":[{"name":"google","issuer":"https://accounts.google.com","client_id":"id"}]},"services":[]})";
        CHECK_THROWS_AS(load_config(write_temp_config(json)), ConfigError);
    }
}

TEST_CASE("oauth config requires https issuers except on loopback")
{
    SECTION("plaintext remote issuer is rejected")
    {
        std::string const json =
            R"({"auth":{"oidc_providers":[{"name":"g","issuer":"http://evil.example.com","client_id":"id","client_secret":"secret"}]},"services":[]})";
        CHECK_THROWS_AS(load_config(write_temp_config(json)), ConfigError);
    }
    SECTION("https issuer is accepted")
    {
        std::string const json =
            R"({"auth":{"oidc_providers":[{"name":"g","issuer":"https://accounts.google.com","client_id":"id","client_secret":"secret"}]},"services":[]})";
        CHECK((load_config(write_temp_config(json)).auth.oidc_providers.size()) == (1));
    }
    SECTION("loopback http issuer is accepted for local development")
    {
        std::string const json =
            R"({"auth":{"oidc_providers":[{"name":"g","issuer":"http://127.0.0.1:9000","client_id":"id","client_secret":"secret"}]},"services":[]})";
        CHECK((load_config(write_temp_config(json)).auth.oidc_providers.size()) == (1));
    }
    SECTION("a host merely prefixed with a loopback name is rejected")
    {
        std::string const json =
            R"({"auth":{"oidc_providers":[{"name":"g","issuer":"http://127.0.0.1.evil.com","client_id":"id","client_secret":"secret"}]},"services":[]})";
        CHECK_THROWS_AS(load_config(write_temp_config(json)), ConfigError);
    }
}

TEST_CASE("oauth config normalizes a trailing slash on external_base_url")
{
    std::string const json = R"({"auth":{"external_base_url":"https://status.example.com/"},"services":[]})";
    CHECK((load_config(write_temp_config(json)).auth.external_base_url) == ("https://status.example.com"));
}

TEST_CASE("oauth config rejects non-https external_base_url")
{
    std::string const json = R"({"auth":{"external_base_url":"http://status.example.com"},"services":[]})";
    CHECK_THROWS_AS(load_config(write_temp_config(json)), ConfigError);
}

TEST_CASE("oauth config validates trusted_proxies as cidr")
{
    SECTION("invalid cidr")
    {
        std::string const json = R"({"auth":{"trusted_proxies":["not-a-cidr"]},"services":[]})";
        CHECK_THROWS_AS(load_config(write_temp_config(json)), ConfigError);
    }
    SECTION("valid cidr")
    {
        std::string const json = R"({"auth":{"trusted_proxies":["10.0.0.0/8","192.168.1.0/24"]},"services":[]})";
        Config const cfg       = load_config(write_temp_config(json));
        CHECK((cfg.auth.trusted_proxies.size()) == (2));
    }
}

TEST_CASE("auth manager provisions admin_identities table with local admin")
{
    auto const dir = unique_temp_dir();
    SqliteDb db(dir / "pinghq.db");
    setup_schema(db);
    AuthManager auth(db);
    auth.provision_first_admin(dir);

    auto const rows = db.query("SELECT identity_key, type, user_id FROM admin_identities", {});
    REQUIRE((rows.size()) == (1));
    CHECK((rows[0][0]) == ("local|admin"));
    CHECK((rows[0][1]) == ("local"));
    CHECK((rows[0][2]) == ("1"));
}

TEST_CASE("auth manager checks admin identity allowlist")
{
    auto const dir = unique_temp_dir();
    SqliteDb db(dir / "pinghq.db");
    setup_schema(db);
    AuthManager auth(db);
    auth.provision_first_admin(dir);

    CHECK(auth.is_identity_allowed("local|admin"));
    CHECK_FALSE(auth.is_identity_allowed("oidc|https://accounts.google.com|12345"));
    REQUIRE(auth.add_identity(1, "oidc|https://accounts.google.com|12345", "oidc"));
    CHECK(auth.is_identity_allowed("oidc|https://accounts.google.com|12345"));
    CHECK((auth.user_for_identity("oidc|https://accounts.google.com|12345")->username) == ("admin"));

    auto identities = auth.list_identities();
    REQUIRE((identities.size()) == (2));
    CHECK((identities[1].type) == ("oidc"));
    CHECK((identities[1].user_id) == (1));
    REQUIRE(auth.remove_identity(identities[1].id));
    CHECK_FALSE(auth.is_identity_allowed("oidc|https://accounts.google.com|12345"));

    // The local break-glass identity is protected from removal.
    CHECK((identities[0].type) == ("local"));
    CHECK_FALSE(auth.remove_identity(identities[0].id));
    CHECK(auth.is_identity_allowed("local|admin"));
}

namespace
{

    using EvpKey = std::unique_ptr<EVP_PKEY, decltype(&EVP_PKEY_free)>;

    EvpKey make_rsa_key()
    {
        EVP_PKEY_CTX* ctx = EVP_PKEY_CTX_new_from_name(nullptr, "RSA", nullptr);
        if (ctx == nullptr || EVP_PKEY_keygen_init(ctx) <= 0 || EVP_PKEY_CTX_set_rsa_keygen_bits(ctx, 2048) <= 0) {
            EVP_PKEY_CTX_free(ctx);
            throw std::runtime_error("cannot initialize RSA key generation");
        }
        EVP_PKEY* key = nullptr;
        bool const ok = EVP_PKEY_keygen(ctx, &key) > 0;
        EVP_PKEY_CTX_free(ctx);
        if (!ok) {
            throw std::runtime_error("RSA key generation failed");
        }
        return {key, &EVP_PKEY_free};
    }

    std::string b64(std::string_view bytes)
    {
        return OidcHelper::base64url_encode(bytes);
    }

    std::string b64_bn(EVP_PKEY* key, char const * name)
    {
        BIGNUM* bn = nullptr;
        if (EVP_PKEY_get_bn_param(key, name, &bn) != 1) {
            throw std::runtime_error("cannot export RSA parameter");
        }
        std::vector<unsigned char> bytes(static_cast<std::size_t>(BN_num_bytes(bn)));
        BN_bn2bin(bn, bytes.data());
        BN_free(bn);
        return b64(std::string_view(reinterpret_cast<char const *>(bytes.data()), bytes.size()));
    }

    std::string jwk_entry(EVP_PKEY* key, std::string_view kid)
    {
        return "{\"kty\":\"RSA\",\"kid\":\"" + std::string(kid) + "\",\"alg\":\"RS256\",\"use\":\"sig\",\"n\":\"" +
               b64_bn(key, OSSL_PKEY_PARAM_RSA_N) + "\",\"e\":\"" + b64_bn(key, OSSL_PKEY_PARAM_RSA_E) + "\"}";
    }

    std::string jwks_for(EVP_PKEY* key)
    {
        return "{\"keys\":[" + jwk_entry(key, "test-key") + "]}";
    }

    std::string make_jwt(EVP_PKEY* key, std::string_view header, std::string_view payload)
    {
        std::string const input = b64(header) + "." + b64(payload);
        EVP_MD_CTX* ctx         = EVP_MD_CTX_new();
        if (ctx == nullptr || EVP_DigestSignInit(ctx, nullptr, EVP_sha256(), nullptr, key) != 1 ||
            EVP_DigestSignUpdate(ctx, input.data(), input.size()) != 1) {
            EVP_MD_CTX_free(ctx);
            throw std::runtime_error("cannot initialize JWT signing");
        }
        std::size_t signature_size = 0;
        EVP_DigestSignFinal(ctx, nullptr, &signature_size);
        std::vector<unsigned char> signature(signature_size);
        EVP_DigestSignFinal(ctx, signature.data(), &signature_size);
        EVP_MD_CTX_free(ctx);

        EVP_MD_CTX* verify = EVP_MD_CTX_new();
        bool const self_ok = EVP_DigestVerifyInit(verify, nullptr, EVP_sha256(), nullptr, key) == 1 &&
                             EVP_DigestVerifyUpdate(verify, input.data(), input.size()) == 1 &&
                             EVP_DigestVerifyFinal(verify, signature.data(), signature_size) == 1;
        EVP_MD_CTX_free(verify);
        if (!self_ok) {
            throw std::runtime_error("JWT self-verification failed");
        }
        return input + "." + b64(std::string_view(reinterpret_cast<char const *>(signature.data()), signature_size));
    }

    std::string claims_json(
        std::string_view issuer,
        std::string_view audience,
        std::string_view subject,
        std::string_view nonce,
        std::int64_t expires_at,
        std::int64_t issued_at)
    {
        std::ostringstream out;
        out << "{\"iss\":\"" << issuer << "\",\"aud\":\"" << audience << "\",\"sub\":\"" << subject << "\",\"nonce\":\""
            << nonce << "\",\"exp\":" << expires_at << ",\"iat\":" << issued_at << "}";
        return out.str();
    }

    struct MockProviderState
    {
            std::mutex mutex;
            std::string discovery;
            std::string jwks;
            std::string token;
            int delay_ms = 0;
    };

    void mock_provider_event(struct mg_connection* c, int ev, void* ev_data)
    {
        if (ev != MG_EV_HTTP_MSG) {
            return;
        }
        auto const * message = static_cast<struct mg_http_message*>(ev_data);
        auto* state          = static_cast<MockProviderState*>(c->fn_data);
        std::string const uri(message->uri.buf, message->uri.len);
        int delay;
        {
            std::lock_guard<std::mutex> lock(state->mutex);
            delay = state->delay_ms;
        }
        if (delay > 0) {
            std::this_thread::sleep_for(std::chrono::milliseconds(delay));
        }
        std::lock_guard<std::mutex> lock(state->mutex);
        if (uri.starts_with("/token")) {
            mg_http_reply(c, 200, "Content-Type: application/json\r\n", "%s", state->token.c_str());
        } else if (uri.starts_with("/jwks")) {
            mg_http_reply(c, 200, "Content-Type: application/json\r\n", "%s", state->jwks.c_str());
        } else if (uri.starts_with("/.well-known/openid-configuration")) {
            mg_http_reply(c, 200, "Content-Type: application/json\r\n", "%s", state->discovery.c_str());
        } else {
            mg_http_reply(c, 404, "Content-Type: text/plain\r\n", "not found");
        }
    }

    class MockProvider
    {
        public:
            MockProvider(EvpKey const & key, std::string const & token)
            {
                state_.jwks  = jwks_for(key.get());
                state_.token = token;
                mg_mgr_init(&mgr_);
                auto* listener = mg_http_listen(&mgr_, "http://127.0.0.1:0", &mock_provider_event, &state_);
                if (listener == nullptr) {
                    mg_mgr_free(&mgr_);
                    throw std::runtime_error("cannot start mock OIDC provider");
                }
                port_   = mg_ntohs(listener->loc.port);
                thread_ = std::thread([this] {
                    while (!stop_.load()) {
                        mg_mgr_poll(&mgr_, 20);
                    }
                });
            }

            ~MockProvider()
            {
                stop_.store(true);
                thread_.join();
                mg_mgr_free(&mgr_);
            }

            std::string issuer() const
            {
                return "http://127.0.0.1:" + std::to_string(port_);
            }

            void set_issuer(std::string const & issuer)
            {
                std::lock_guard<std::mutex> lock(state_.mutex);
                state_.discovery = "{\"issuer\":\"" + issuer + "\",\"authorization_endpoint\":\"" + issuer +
                                   "/authorize\",\"token_endpoint\":\"" + issuer + "/token\",\"jwks_uri\":\"" + issuer +
                                   "/jwks\"}";
            }

            void set_delay(int milliseconds)
            {
                std::lock_guard<std::mutex> lock(state_.mutex);
                state_.delay_ms = milliseconds;
            }

            void set_discovery_raw(std::string const & discovery)
            {
                std::lock_guard<std::mutex> lock(state_.mutex);
                state_.discovery = discovery;
            }

            void set_token_raw(std::string const & token)
            {
                std::lock_guard<std::mutex> lock(state_.mutex);
                state_.token = token;
            }

            void set_nonce(EvpKey const & key, std::string const & issuer, std::string const & nonce)
            {
                auto const now        = std::chrono::duration_cast<std::chrono::seconds>(
                                            std::chrono::system_clock::now().time_since_epoch())
                                            .count();
                std::string const jwt = make_jwt(
                    key.get(),
                    R"({"alg":"RS256","typ":"JWT","kid":"test-key"})",
                    claims_json(issuer, "client-id", "subject-42", nonce, now + 300, now - 10));
                std::string const response =
                    "{\"access_token\":\"access\",\"id_token\":\"" + jwt + "\",\"expires_in\":3600}";
                std::lock_guard<std::mutex> lock(state_.mutex);
                state_.token = response;
            }

        private:
            MockProviderState state_;
            struct mg_mgr mgr_{};
            std::atomic<bool> stop_{false};
            std::thread thread_;
            std::uint16_t port_ = 0;
    };

} // namespace

TEST_CASE("oidc base64url encodes and decodes binary data")
{
    std::string const bytes("hello\x00\xff\x01", 8);
    std::string const encoded = OidcHelper::base64url_encode(bytes);
    CHECK((encoded.find('+')) == (std::string::npos));
    CHECK((encoded.find('/')) == (std::string::npos));
    CHECK((encoded.find('=')) == (std::string::npos));
    CHECK((OidcHelper::base64url_decode(encoded)) == (bytes));
    CHECK_THROWS_AS(OidcHelper::base64url_decode("not@base64"), std::runtime_error);
}

TEST_CASE("oidc pkce challenge matches the rfc 7636 test vector")
{
    std::string const verifier  = "dBjftJeZ4CVP-mB92K27uhbUJU1p1r_wW1gFWFOEjXk";
    std::string const challenge = OidcHelper::pkce_challenge(verifier);
    CHECK((challenge) == ("E9Melhoa2OwvFrEMTJguCHaoeK1t8URWbuGJSstw-cM"));
}

TEST_CASE("oidc generated pkce verifier and challenge are well formed")
{
    auto const [verifier, challenge] = OidcHelper::generate_pkce();
    CHECK((verifier.size()) >= (43U));
    CHECK((verifier.size()) <= (128U));
    CHECK((challenge) == (OidcHelper::pkce_challenge(verifier)));
}

TEST_CASE("oidc state and nonce are random and at least 32 characters")
{
    auto const state1 = OidcHelper::generate_state();
    auto const state2 = OidcHelper::generate_state();
    auto const nonce1 = OidcHelper::generate_nonce();
    auto const nonce2 = OidcHelper::generate_nonce();
    CHECK((state1.size()) >= (32U));
    CHECK((state1) != (state2));
    CHECK((nonce1.size()) >= (32U));
    CHECK((nonce1) != (nonce2));
}

TEST_CASE("oidc validates a correctly signed id token and extracts the subject")
{
    auto key = make_rsa_key();
    auto const now =
        std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
    std::string const token = make_jwt(
        key.get(),
        R"({"alg":"RS256","typ":"JWT","kid":"test-key"})",
        claims_json("https://accounts.google.com", "client-id", "subject-42", "nonce-1", now + 300, now - 10));

    auto const result = OidcHelper::validate_id_token(
        token, "https://accounts.google.com", "client-id", "nonce-1", jwks_for(key.get()));
    INFO(result.error);
    REQUIRE(result.valid);
    CHECK((result.subject) == ("subject-42"));
    CHECK((result.issuer) == ("https://accounts.google.com"));
    CHECK(result.error.empty());
}

TEST_CASE("oidc rejects id tokens that fail claims or signature validation")
{
    auto key = make_rsa_key();
    auto const now =
        std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
    std::string const jwks  = jwks_for(key.get());
    std::string const token = make_jwt(
        key.get(),
        R"({"alg":"RS256","typ":"JWT","kid":"test-key"})",
        claims_json("https://accounts.google.com", "client-id", "subject-42", "nonce-1", now + 300, now - 10));

    CHECK_FALSE(OidcHelper::validate_id_token("", "https://accounts.google.com", "client-id", "nonce-1", jwks).valid);
    CHECK_FALSE(
        OidcHelper::validate_id_token("not-a-jwt", "https://accounts.google.com", "client-id", "nonce-1", jwks).valid);
    CHECK_FALSE(OidcHelper::validate_id_token(token, "https://evil.example", "client-id", "nonce-1", jwks).valid);
    CHECK_FALSE(
        OidcHelper::validate_id_token(token, "https://accounts.google.com", "other-client", "nonce-1", jwks).valid);
    CHECK_FALSE(
        OidcHelper::validate_id_token(token, "https://accounts.google.com", "client-id", "other-nonce", jwks).valid);
    CHECK_FALSE(
        OidcHelper::validate_id_token(
            token.substr(0, token.size() - 2) + "AA", "https://accounts.google.com", "client-id", "nonce-1", jwks)
            .valid);
    std::string const expired = make_jwt(
        key.get(),
        R"({"alg":"RS256","typ":"JWT","kid":"test-key"})",
        claims_json("https://accounts.google.com", "client-id", "subject-42", "nonce-1", now - 100, now - 200));
    CHECK_FALSE(
        OidcHelper::validate_id_token(expired, "https://accounts.google.com", "client-id", "nonce-1", jwks).valid);
}

TEST_CASE("oidc tries every candidate jwks key when the token has no kid")
{
    auto key   = make_rsa_key();
    auto decoy = make_rsa_key();
    auto const now =
        std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
    std::string const token = make_jwt(
        key.get(),
        R"({"alg":"RS256","typ":"JWT"})",
        claims_json("https://accounts.google.com", "client-id", "subject-42", "nonce-1", now + 300, now - 10));
    // The first RSA key does not match; verification must fall through to the second.
    std::string const jwks =
        "{\"keys\":[" + jwk_entry(decoy.get(), "decoy") + "," + jwk_entry(key.get(), "real") + "]}";

    auto const result =
        OidcHelper::validate_id_token(token, "https://accounts.google.com", "client-id", "nonce-1", jwks);
    INFO(result.error);
    CHECK(result.valid);
}

TEST_CASE("oidc discovery rejects malformed documents")
{
    auto key = make_rsa_key();
    MockProvider provider(key, "");
    provider.set_issuer(provider.issuer());

    provider.set_discovery_raw("not json");
    CHECK_THROWS_AS(OidcHelper::fetch_discovery(provider.issuer()), std::runtime_error);
    provider.set_discovery_raw("[]");
    CHECK_THROWS_AS(OidcHelper::fetch_discovery(provider.issuer()), std::runtime_error);
    provider.set_discovery_raw("{\"issuer\":\"x\"}");
    CHECK_THROWS_AS(OidcHelper::fetch_discovery(provider.issuer()), std::runtime_error);
}

TEST_CASE("oidc token exchange surfaces provider errors")
{
    auto key = make_rsa_key();
    MockProvider provider(key, "");
    provider.set_issuer(provider.issuer());
    auto const discovery = OidcHelper::fetch_discovery(provider.issuer());
    auto const exchange  = [&discovery] {
        return OidcHelper::exchange_code(discovery.token_endpoint, "id", "secret", "http://x/cb", "code", "verifier");
    };

    provider.set_token_raw("");
    CHECK((exchange().error) == ("malformed token response"));
    provider.set_token_raw("[]");
    CHECK((exchange().error) == ("token response is not an object"));
    provider.set_token_raw("{\"error\":\"invalid_grant\"}");
    CHECK((exchange().error) == ("invalid_grant"));
    provider.set_token_raw("{\"access_token\":\"a\"}");
    CHECK((exchange().error) == ("token response has no id_token"));
}

TEST_CASE("oidc http client fails fast for an unreachable provider")
{
    CHECK_THROWS_AS(OidcHelper::http_get("http://127.0.0.1:1/"), std::runtime_error);
}

TEST_CASE("oidc base64url accepts padding")
{
    CHECK((OidcHelper::base64url_decode("aGVsbG8=")) == ("hello"));
    CHECK_THROWS_AS(OidcHelper::base64url_decode("A"), std::runtime_error); // invalid length
}

TEST_CASE("oidc rejects malformed jwks without throwing")
{
    auto key = make_rsa_key();
    auto const now =
        std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
    std::string const token = make_jwt(
        key.get(),
        R"({"alg":"RS256","typ":"JWT","kid":"test-key"})",
        claims_json("https://accounts.google.com", "client-id", "subject-42", "nonce-1", now + 300, now - 10));
    // "n" is not valid base64url: a validation error, never an exception.
    std::string const jwks = "{\"keys\":[{\"kty\":\"RSA\",\"kid\":\"test-key\",\"n\":\"!!!\",\"e\":\"AQAB\"}]}";
    OidcHelper::IdTokenValidation result;
    CHECK_NOTHROW(
        result = OidcHelper::validate_id_token(token, "https://accounts.google.com", "client-id", "nonce-1", jwks));
    CHECK_FALSE(result.valid);
    // An empty modulus has no key either.
    result = OidcHelper::validate_id_token(
        token,
        "https://accounts.google.com",
        "client-id",
        "nonce-1",
        "{\"keys\":[{\"kty\":\"RSA\",\"kid\":\"test-key\",\"n\":\"\",\"e\":\"AQAB\"}]}");
    CHECK_FALSE(result.valid);
}

TEST_CASE("oidc fetches discovery and exchanges an authorization code")
{
    auto key = make_rsa_key();
    auto const now =
        std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
    std::string const token = make_jwt(
        key.get(),
        R"({"alg":"RS256","typ":"JWT","kid":"test-key"})",
        claims_json("issuer", "client-id", "subject-42", "nonce-1", now + 300, now - 10));
    std::string const token_response =
        "{\"access_token\":\"access\",\"id_token\":\"" + token + "\",\"expires_in\":3600,\"token_type\":\"Bearer\"}";
    MockProvider provider(key, token_response);
    provider.set_issuer(provider.issuer());

    auto const discovery = OidcHelper::fetch_discovery(provider.issuer());
    CHECK((discovery.issuer) == (provider.issuer()));
    CHECK((discovery.token_endpoint) == (provider.issuer() + "/token"));
    CHECK((discovery.jwks_uri) == (provider.issuer() + "/jwks"));

    auto const response = OidcHelper::exchange_code(
        discovery.token_endpoint,
        "client-id",
        "client-secret",
        "http://localhost/redirect",
        "the-code",
        "the-verifier");
    CHECK((response.access_token) == ("access"));
    CHECK((response.id_token) == (token));
    CHECK((response.expires_in) == (3600));

    std::string const jwks = OidcHelper::http_get(discovery.jwks_uri);
    INFO("jwks_size=" << jwks.size() << " token_match=" << (response.id_token == token));
    auto const validated =
        OidcHelper::validate_id_token(response.id_token, "issuer", "client-id", "nonce-1", jwks_for(key.get()));
    INFO(validated.error);
    REQUIRE(validated.valid);
    CHECK((validated.subject) == ("subject-42"));
}

namespace
{

    std::string url_decode(std::string_view text)
    {
        std::string decoded;
        for (std::size_t i = 0; i < text.size(); ++i) {
            if (text[i] == '%' && i + 2U < text.size()) {
                auto const hex_digit = [](char ch) -> int {
                    if (ch >= '0' && ch <= '9') {
                        return ch - '0';
                    }
                    if (ch >= 'a' && ch <= 'f') {
                        return ch - 'a' + 10;
                    }
                    if (ch >= 'A' && ch <= 'F') {
                        return ch - 'A' + 10;
                    }
                    return -1;
                };
                int const high = hex_digit(text[i + 1]);
                int const low  = hex_digit(text[i + 2]);
                if (high >= 0 && low >= 0) {
                    decoded.push_back(static_cast<char>((high << 4) | low));
                    i += 2U;
                    continue;
                }
            }
            decoded.push_back(text[i] == '+' ? ' ' : text[i]);
        }
        return decoded;
    }

    std::string url_query_value(std::string_view url, std::string_view key)
    {
        auto const question = url.find('?');
        if (question == std::string_view::npos) {
            return {};
        }
        std::string_view const query = url.substr(question + 1);
        std::size_t start            = 0;
        while (start <= query.size()) {
            auto end = query.find('&', start);
            if (end == std::string_view::npos) {
                end = query.size();
            }
            std::string_view const pair = query.substr(start, end - start);
            if (pair.substr(0, key.size() + 1) == std::string(key) + "=") {
                return url_decode(pair.substr(key.size() + 1));
            }
            if (end == query.size()) {
                break;
            }
            start = end + 1;
        }
        return {};
    }

    struct OidcWebFixture
    {
            Storage storage;
            Config cfg;
            WebServer server;
            std::filesystem::path dir;

            OidcWebFixture(
                std::string const & issuer,
                bool allowlisted,
                std::vector<std::string> const & trusted_proxies = {},
                bool must_change_password                        = false) :
                server(storage), dir(unique_temp_dir())
            {
                SqliteDb db(dir / "pinghq.db");
                db.exec(
                    "CREATE TABLE admin (id INTEGER PRIMARY KEY CHECK (id=1), password_hash TEXT NOT NULL, "
                    "must_change_password INTEGER NOT NULL DEFAULT 1, created_at TEXT NOT NULL)");
                // A real Argon2id hash: an OIDC session still needs a local
                // password for step-up verification. Cheap parameters keep the
                // suite fast; any valid encoded hash verifies.
                char hash[128]{};
                REQUIRE(
                    argon2id_hash_encoded(
                        1, 4096, 1, "a-very-long-new-password", 24, "fixedsalt", 10, 32, hash, sizeof(hash)) ==
                    ARGON2_OK);
                REQUIRE(db.execute(
                    "INSERT INTO admin (id, password_hash, must_change_password, created_at) VALUES (1, ?, ?, ?)",
                    {hash, must_change_password ? "1" : "0", "2026-01-01T00:00:00Z"}));
                db.exec(
                    "CREATE TABLE sessions (token TEXT PRIMARY KEY, csrf_token TEXT NOT NULL, "
                    "created_at TEXT NOT NULL, expires_at TEXT NOT NULL)");
                db.exec(
                    "CREATE TABLE admin_identities (id INTEGER PRIMARY KEY AUTOINCREMENT, "
                    "identity_key TEXT NOT NULL UNIQUE, type TEXT NOT NULL, created_at TEXT NOT NULL)");
                if (allowlisted) {
                    REQUIRE(db.execute(
                        "INSERT INTO admin_identities (identity_key, type, created_at) VALUES (?, ?, ?)",
                        {"oidc|" + issuer + "|subject-42", "oidc", "2026-01-01T00:00:00Z"}));
                }

                cfg.web.enabled = true;
                cfg.web.bind    = "127.0.0.1";
                cfg.web.port    = 0;
                cfg.data_dir    = dir.string();
                OidcProvider provider;
                provider.name          = "google";
                provider.issuer        = issuer;
                provider.client_id     = "client-id";
                provider.client_secret = "secret";
                provider.scopes        = {"openid", "email"};
                provider.button_text   = "Login with Google";
                provider.button_color  = "#4285F4";
                cfg.auth.oidc_providers.push_back(provider);
                cfg.auth.trusted_proxies = trusted_proxies;
                server.start(cfg);
            }

            ~OidcWebFixture()
            {
                server.stop();
            }

            // Completes a full OIDC login and returns the session cookie.
            std::string oidc_login(EvpKey const & key, MockProvider& provider)
            {
                auto const start = http_get(server.port(), "/login/oidc?provider=google");
                if (start.status != 303) {
                    throw std::runtime_error("oidc_login: start failed");
                }
                std::string const location = start.header("Location");
                provider.set_nonce(key, provider.issuer(), url_query_value(location, "nonce"));
                auto const callback = http_get(
                    server.port(), "/login/oauth_redirect?code=valid&state=" + url_query_value(location, "state"));
                if (callback.status != 303) {
                    throw std::runtime_error("oidc_login: callback failed");
                }
                auto const set_cookie = callback.header("Set-Cookie");
                return set_cookie.substr(0, set_cookie.find(';'));
            }
    };

} // namespace

TEST_CASE("web login page shows configured oidc provider buttons")
{
    auto const dir = unique_temp_dir();
    Storage storage;
    Config cfg;
    cfg.web.enabled = true;
    cfg.web.bind    = "127.0.0.1";
    cfg.web.port    = 0;
    cfg.data_dir    = dir.string();
    OidcProvider provider;
    provider.name          = "google";
    provider.issuer        = "https://accounts.google.com";
    provider.client_id     = "id";
    provider.client_secret = "secret";
    provider.button_text   = "Login with Google";
    provider.button_color  = "#4285F4";
    cfg.auth.oidc_providers.push_back(provider);

    WebServer server(storage);
    server.start(cfg);
    auto const response = http_get(server.port(), "/login");
    CHECK((response.status) == (200));
    CHECK(response.body.find("name=\"viewport\"") != std::string::npos);
    CHECK(response.body.find("Login with Google") != std::string::npos);
    CHECK(response.body.find("/login/oidc?provider=google") != std::string::npos);
    CHECK(response.body.find("#4285F4") != std::string::npos);
    server.stop();

    Storage plain_storage;
    Config plain_cfg;
    plain_cfg.web.enabled = true;
    plain_cfg.web.bind    = "127.0.0.1";
    plain_cfg.web.port    = 0;
    plain_cfg.data_dir    = unique_temp_dir().string();
    WebServer plain_server(plain_storage);
    plain_server.start(plain_cfg);
    auto const plain = http_get(plain_server.port(), "/login");
    CHECK((plain.status) == (200));
    CHECK(plain.body.find("/login/oidc?provider=") == std::string::npos);
    plain_server.stop();
}

TEST_CASE("web oidc redirect rejects missing and unknown state")
{
    auto key = make_rsa_key();
    MockProvider provider(key, "");
    OidcWebFixture fixture(provider.issuer(), false);
    auto port = fixture.server.port();

    CHECK((http_get(port, "/login/oauth_redirect").status) == (400));
    CHECK((http_get(port, "/login/oauth_redirect?code=abc").status) == (400));
    CHECK((http_get(port, "/login/oauth_redirect?state=abc").status) == (400));
    CHECK((http_get(port, "/login/oauth_redirect?code=abc&state=unknown").status) == (400));
    CHECK((http_get(port, "/login/oidc?provider=unknown").status) == (400));
}

TEST_CASE("web oidc start redirects to provider with pkce and state")
{
    auto key = make_rsa_key();
    MockProvider provider(key, "");
    provider.set_issuer(provider.issuer());
    OidcWebFixture fixture(provider.issuer(), true);

    auto const response = http_get(fixture.server.port(), "/login/oidc?provider=google");
    REQUIRE((response.status) == (303));
    std::string const location = response.header("Location");
    CHECK(location.starts_with(provider.issuer() + "/authorize?"));
    CHECK_FALSE(url_query_value(location, "code_challenge").empty());
    CHECK((url_query_value(location, "code_challenge_method")) == ("S256"));
    CHECK_FALSE(url_query_value(location, "state").empty());
    CHECK_FALSE(url_query_value(location, "nonce").empty());
    CHECK(url_query_value(location, "redirect_uri").find("/login/oauth_redirect") != std::string::npos);
    CHECK((url_query_value(location, "client_id")) == ("client-id"));
    CHECK((url_query_value(location, "scope")) == ("openid email"));
}

TEST_CASE("web oidc callback issues a session for an allowlisted identity")
{
    auto key = make_rsa_key();
    MockProvider provider(key, "");
    provider.set_issuer(provider.issuer());
    OidcWebFixture fixture(provider.issuer(), true);
    auto port = fixture.server.port();

    auto const start = http_get(port, "/login/oidc?provider=google");
    REQUIRE((start.status) == (303));
    std::string const location = start.header("Location");
    std::string const state    = url_query_value(location, "state");
    std::string const nonce    = url_query_value(location, "nonce");
    REQUIRE_FALSE(state.empty());
    REQUIRE_FALSE(nonce.empty());
    provider.set_nonce(key, provider.issuer(), nonce);

    auto const callback = http_get(port, "/login/oauth_redirect?code=valid&state=" + state);
    REQUIRE((callback.status) == (303));
    CHECK((callback.header("Location")) == ("/"));
    std::string const cookie = callback.header("Set-Cookie");
    REQUIRE(cookie.find("pinghq_session=") != std::string::npos);
    auto const cookie_start   = cookie.find("pinghq_session=") + 15;
    auto const cookie_end     = cookie.find(';', cookie_start);
    std::string const session = cookie.substr(cookie_start, cookie_end - cookie_start);
    CHECK((http_get(port, "/", "pinghq_session=" + session).status) == (200));
}

TEST_CASE("web oidc callback redirects to password change when required")
{
    auto key = make_rsa_key();
    MockProvider provider(key, "");
    provider.set_issuer(provider.issuer());
    OidcWebFixture fixture(provider.issuer(), true, {}, true);
    auto port = fixture.server.port();

    auto const start = http_get(port, "/login/oidc?provider=google");
    REQUIRE((start.status) == (303));
    std::string const location = start.header("Location");
    provider.set_nonce(key, provider.issuer(), url_query_value(location, "nonce"));

    auto const callback =
        http_get(port, "/login/oauth_redirect?code=valid&state=" + url_query_value(location, "state"));
    REQUIRE((callback.status) == (303));
    CHECK((callback.header("Location")) == ("/admin/password"));
}

TEST_CASE("web oidc callback rejects identities outside the allowlist")
{
    auto key = make_rsa_key();
    MockProvider provider(key, "");
    provider.set_issuer(provider.issuer());
    OidcWebFixture fixture(provider.issuer(), false);
    auto port = fixture.server.port();

    auto const start = http_get(port, "/login/oidc?provider=google");
    REQUIRE((start.status) == (303));
    std::string const location = start.header("Location");
    std::string const state    = url_query_value(location, "state");
    provider.set_nonce(key, provider.issuer(), url_query_value(location, "nonce"));

    auto const callback = http_get(port, "/login/oauth_redirect?code=valid&state=" + state);
    CHECK((callback.status) == (403));
}

TEST_CASE("web oidc redirect uri trusts forwarded headers only from trusted proxies")
{
    auto key = make_rsa_key();
    MockProvider provider(key, "");
    provider.set_issuer(provider.issuer());
    std::string const forwarded = "X-Forwarded-Host: status.example.com\r\nX-Forwarded-Proto: https\r\n";

    OidcWebFixture trusted(provider.issuer(), true, {"127.0.0.1/32"});
    auto const trusted_response =
        http_request(trusted.server.port(), "/login/oidc?provider=google", "GET", "", "", "", forwarded);
    REQUIRE((trusted_response.status) == (303));
    CHECK(
        (url_query_value(trusted_response.header("Location"), "redirect_uri")) ==
        ("https://status.example.com/login/oauth_redirect"));

    OidcWebFixture untrusted(provider.issuer(), true);
    auto const untrusted_response =
        http_request(untrusted.server.port(), "/login/oidc?provider=google", "GET", "", "", "", forwarded);
    REQUIRE((untrusted_response.status) == (303));
    CHECK(untrusted_response.header("Location").find("redirect_uri=http%3A%2F%2F127.0.0.1") != std::string::npos);
}

TEST_CASE("admin identities page lists, adds and removes identities")
{
    auto key = make_rsa_key();
    MockProvider provider(key, "");
    provider.set_issuer(provider.issuer());
    OidcWebFixture fixture(provider.issuer(), true);
    auto const port    = fixture.server.port();
    auto const session = fixture.oidc_login(key, provider);

    auto const page = http_get(port, "/admin/identities", session);
    REQUIRE((page.status) == (200));
    CHECK(page.body.find("local|admin") != std::string::npos);
    CHECK(page.body.find("break-glass") != std::string::npos);
    auto const csrf = extract_hidden(page.body, "csrf");
    REQUIRE_FALSE(csrf.empty());

    // Sensitive identity mutations require a recent re-verification.
    auto const verified = http_post(
        port,
        "/admin/reverify",
        "password=" + urlencode("a-very-long-new-password") + "&csrf=" + urlencode(csrf),
        session);
    REQUIRE((verified.status) == (303));

    std::string const identity = "oidc|https://accounts.google.com|42";
    auto const added           = http_post(
        port,
        "/admin/identities",
        "identity_key=" + urlencode(identity) + "&type=oidc&user_id=1&csrf=" + urlencode(csrf),
        session);
    CHECK((added.status) == (303));
    CHECK(http_get(port, "/admin/identities", session).body.find(identity) != std::string::npos);

    SqliteDb db(fixture.dir / "pinghq.db");
    auto const rows = db.query("SELECT id FROM admin_identities WHERE identity_key = ?", {identity});
    REQUIRE((rows.size()) == (1));
    auto const removed =
        http_post(port, "/admin/identities/delete", "id=" + rows[0][0] + "&csrf=" + urlencode(csrf), session);
    CHECK((removed.status) == (303));
    CHECK(http_get(port, "/admin/identities", session).body.find(identity) == std::string::npos);
}

TEST_CASE("web oidc provider latency does not stall other requests")
{
    auto key = make_rsa_key();
    MockProvider provider(key, "");
    provider.set_issuer(provider.issuer());
    provider.set_delay(1500);
    OidcWebFixture fixture(provider.issuer(), true);
    auto port = fixture.server.port();

    std::thread slow_client([&] {
        (void)http_get(port, "/login/oidc?provider=google");
    });
    std::this_thread::sleep_for(std::chrono::milliseconds(200));

    auto const started   = std::chrono::steady_clock::now();
    auto const dashboard = http_get(port, "/");
    auto const elapsed =
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - started).count();
    CHECK((dashboard.status) == (200));
    CHECK((elapsed) < (1000));
    slow_client.join();
}
