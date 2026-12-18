// Copyright 2026 Jens A. Koch.
// SPDX-License-Identifier: MIT
// This file is part of jakoch/pinghq.

#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace pinghq_fuzz
{

    // Upper bound for a single fuzz input. The targets parse small documents;
    // anything larger only wastes memory and time in the sanitizer build.
    constexpr std::size_t kMaxInputBytes = 64U * 1024U;

    inline std::string as_string(std::uint8_t const * data, std::size_t size)
    {
        return {reinterpret_cast<char const *>(data), size};
    }

    // Splits the input at `separator` into exactly `field_count` fields,
    // padding missing fields with empty strings. Used to map one fuzz input
    // onto the parameters of a multi-argument API.
    inline std::vector<std::string> split_fields(
        std::uint8_t const * data, std::size_t size, std::size_t field_count, char separator = '\n')
    {
        std::vector<std::string> fields;
        std::size_t begin = 0;
        while (fields.size() < field_count && begin <= size) {
            std::size_t end = begin;
            while (end < size && data[end] != static_cast<std::uint8_t>(separator)) {
                ++end;
            }
            fields.emplace_back(reinterpret_cast<char const *>(data + begin), end - begin);
            if (end == size) {
                break;
            }
            begin = end + 1;
        }
        while (fields.size() < field_count) {
            fields.emplace_back();
        }
        return fields;
    }

} // namespace pinghq_fuzz
