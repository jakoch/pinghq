// Copyright 2026 Jens A. Koch.
// SPDX-License-Identifier: MIT
// This file is part of jakoch/pinghq.

// Fuzz target: ConfigValidation validate_from_form(std::map<std::string, std::string> const &)
//
// The config UI hands raw form fields to validate_from_form(), which decides
// which section they belong to and parses every integer, enum and URL-ish
// value. The fuzz input is interpreted as an `application/x-www-form-urlencoded`
// body so a single byte string maps onto the map argument.

#include <cstddef>
#include <cstdint>
#include <map>
#include <string>
#include <string_view>

#include "core/config/Config.h"
#include "fuzz_input.h"

namespace
{

    std::map<std::string, std::string> form_from_input(std::uint8_t const * data, std::size_t size)
    {
        std::map<std::string, std::string> form;
        std::string_view const body(reinterpret_cast<char const *>(data), size);
        std::size_t begin = 0;
        // Bound the map: a huge input must not turn into a huge form.
        while (begin < body.size() && form.size() < 64) {
            std::size_t const end = body.find('&', begin);
            std::string_view pair =
                body.substr(begin, end == std::string_view::npos ? std::string_view::npos : end - begin);
            if (!pair.empty()) {
                auto const equals = pair.find('=');
                if (equals == std::string_view::npos) {
                    form[std::string(pair)] = {};
                } else {
                    form[std::string(pair.substr(0, equals))] = std::string(pair.substr(equals + 1));
                }
            }
            if (end == std::string_view::npos) {
                break;
            }
            begin = end + 1;
        }
        return form;
    }

} // namespace

extern "C" int LLVMFuzzerTestOneInput(std::uint8_t const * data, std::size_t size)
{
    if (size > pinghq_fuzz::kMaxInputBytes) {
        return 0;
    }
    auto const form = form_from_input(data, size);
    (void)validate_from_form(form);
    return 0;
}
