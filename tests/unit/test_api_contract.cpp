// Copyright 2025-2026 Jens A. Koch.
// SPDX-License-Identifier: MIT
// This file is part of jakoch/pinghq.

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

#include <openssl/evp.h>
#include <simdjson.h>

#include "core/config/Config.h"
#include "core/config/Service.h"
#include "core/storage/Storage.h"
#include "core/web/WebServer.h"
#include "http_client.h"
#include "test_util.h"

namespace
{

    // The spec is read from the source tree: docs/openapi.json is generated
    // from docs/openapi.yaml by build-tools/openapi-json.sh and pins the YAML
    // source in x-source-sha256.
    constexpr std::string_view kOpenApiYaml = "docs/openapi.yaml";
    constexpr std::string_view kOpenApiJson = "docs/openapi.json";

    std::filesystem::path source_file(std::string_view relative)
    {
        return std::filesystem::path(PINGHQ_SOURCE_DIR) / relative;
    }

    std::string sha256_hex(std::string_view data)
    {
        std::array<unsigned char, EVP_MAX_MD_SIZE> digest{};
        unsigned int length = 0;
        if (EVP_Digest(data.data(), data.size(), digest.data(), &length, EVP_sha256(), nullptr) != 1) {
            throw std::runtime_error("SHA-256 digest failed");
        }
        constexpr std::string_view hex = "0123456789abcdef";
        std::string out;
        out.reserve(length * 2);
        for (unsigned int i = 0; i < length; ++i) {
            auto const byte = static_cast<unsigned int>(digest.at(i));
            out.push_back(hex.at(byte >> 4));
            out.push_back(hex.at(byte & 0x0FU));
        }
        return out;
    }

    // True when docs/openapi.json exists and its recorded source hash matches
    // the current docs/openapi.yaml.
    bool openapi_source_up_to_date()
    {
        std::error_code ec;
        if (!std::filesystem::exists(source_file(kOpenApiJson), ec)) {
            return false;
        }
        simdjson::dom::parser parser;
        simdjson::dom::element doc;
        if (parser.parse(read_text(source_file(kOpenApiJson))).get(doc) != simdjson::SUCCESS) {
            return false;
        }
        std::string_view recorded;
        if (doc.at_key("x-source-sha256").get_string().get(recorded) != simdjson::SUCCESS) {
            return false;
        }
        return recorded == sha256_hex(read_text(source_file(kOpenApiYaml)));
    }

    // The committed JSON copy of the OpenAPI document. The dom tree stays valid
    // as long as the parser member outlives it.
    struct OpenApiSpec
    {
            simdjson::dom::parser parser;
            simdjson::dom::element doc;

            OpenApiSpec()
            {
                auto const text = read_text(source_file(kOpenApiJson));
                if (parser.parse(text).get(doc) != simdjson::SUCCESS) {
                    FAIL("docs/openapi.json is not valid JSON - run build-tools/openapi-json.sh");
                }
            }
    };

    simdjson::dom::element schema(OpenApiSpec const & spec, std::string_view name)
    {
        simdjson::dom::element result;
        if (spec.doc.at_key("components").at_key("schemas").at_key(name).get(result) != simdjson::SUCCESS) {
            throw std::runtime_error("OpenAPI schema not found: " + std::string(name));
        }
        return result;
    }

    // The "required" list of an object schema, as property names.
    std::vector<std::string> required_fields(simdjson::dom::element object_schema)
    {
        std::vector<std::string> fields;
        simdjson::dom::array required;
        if (object_schema.at_key("required").get_array().get(required) != simdjson::SUCCESS) {
            return fields;
        }
        for (auto field : required) {
            std::string_view name;
            if (field.get_string().get(name) == simdjson::SUCCESS) {
                fields.emplace_back(name);
            }
        }
        return fields;
    }

    // Every property the spec marks required must be present in the object.
    void check_required_fields(
        simdjson::dom::element object, std::vector<std::string> const & fields, std::string_view label)
    {
        REQUIRE(object.is_object());
        for (std::string const & field : fields) {
            INFO(label << " is missing required field '" << field << "'");
            CHECK((object.at_key(field).error()) == (simdjson::SUCCESS));
        }
    }

    // One fresh web server and data directory per contract test, mirroring the
    // setup in tests/unit/test_rest_api.cpp.
    struct ContractTestSetup
    {
            std::filesystem::path dir;
            Storage storage;
            std::shared_ptr<Service> service;
            Config cfg;
            WebServer server;

            ContractTestSetup() : dir(unique_temp_dir()), service(std::make_shared<Service>()), server(storage)
            {
                service->id     = "web";
                service->name   = "Web";
                service->status = ServiceStatus::Up;
                storage.set_services({service});
                cfg.web.enabled = true;
                cfg.web.bind    = "127.0.0.1";
                cfg.web.port    = 0;
                cfg.data_dir    = dir.string();
                server.start(cfg);
            }

            uint16_t port() const
            {
                return server.port();
            }
    };

} // namespace

TEST_CASE("the committed OpenAPI JSON matches the YAML source")
{
    INFO("regenerate docs/openapi.json with build-tools/openapi-json.sh");
    CHECK(openapi_source_up_to_date());
}

TEST_CASE("status responses carry every documented field")
{
    OpenApiSpec const spec;
    auto const status_required  = required_fields(schema(spec, "Status"));
    auto const service_required = required_fields(schema(spec, "Service"));
    REQUIRE_FALSE(status_required.empty());
    REQUIRE_FALSE(service_required.empty());

    ContractTestSetup const t;
    auto const response = http_get(t.port(), "/api/v1/status");
    REQUIRE((response.status) == (200));
    REQUIRE((response.content_type) == ("application/json; charset=utf-8"));

    simdjson::dom::parser parser;
    simdjson::dom::element const doc = parser.parse(response.body);
    check_required_fields(doc, status_required, "Status");

    simdjson::dom::array services;
    REQUIRE((doc.at_key("services").get_array().get(services)) == (simdjson::SUCCESS));
    for (simdjson::dom::element const service : services) {
        check_required_fields(service, service_required, "Service");
    }
}

TEST_CASE("error responses match the documented envelope")
{
    OpenApiSpec const spec;
    auto const envelope_schema   = schema(spec, "ErrorEnvelope");
    auto const envelope_required = required_fields(envelope_schema);
    auto const error_required    = required_fields(envelope_schema.at_key("properties").at_key("error"));
    REQUIRE_FALSE(envelope_required.empty());
    REQUIRE_FALSE(error_required.empty());

    ContractTestSetup const t;
    auto const response = http_get(t.port(), "/api/v1/incidents"); // no session cookie
    REQUIRE((response.status) == (401));
    REQUIRE((response.content_type) == ("application/json; charset=utf-8"));

    simdjson::dom::parser parser;
    simdjson::dom::element const doc = parser.parse(response.body);
    check_required_fields(doc, envelope_required, "ErrorEnvelope");

    simdjson::dom::element const error = doc.at_key("error");
    check_required_fields(error, error_required, "ErrorEnvelope.error");

    std::string_view code;
    std::string_view message;
    std::int64_t status = 0;
    CHECK((error.at_key("code").get_string().get(code)) == (simdjson::SUCCESS));
    CHECK((error.at_key("message").get_string().get(message)) == (simdjson::SUCCESS));
    CHECK((error.at_key("status").get_int64().get(status)) == (simdjson::SUCCESS));
    CHECK_FALSE(code.empty());
    CHECK_FALSE(message.empty());
    // Documented: "status" mirrors the HTTP status.
    CHECK((status) == (static_cast<std::int64_t>(response.status)));
}
