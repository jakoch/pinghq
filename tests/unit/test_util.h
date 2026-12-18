// Copyright 2026 Jens A. Koch.
// SPDX-License-Identifier: MIT
// This file is part of jakoch/pinghq.

#pragma once

#include <atomic>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <stdexcept>
#include <string>
#include <vector>

namespace test_util_detail
{

    inline std::vector<std::filesystem::path>& temp_dirs()
    {
        static auto* dirs = new std::vector<std::filesystem::path>();
        return *dirs;
    }

    struct TempDirCleanup
    {
            ~TempDirCleanup()
            {
                std::error_code ec;
                for (auto const & dir : temp_dirs()) {
                    std::filesystem::remove_all(dir, ec);
                }
            }
    };

    inline void register_cleanup()
    {
        // Function-local static: constructed once, removed at process exit.
        static auto* cleanup = new TempDirCleanup();
        (void)cleanup;
    }

} // namespace test_util_detail

// Returns a fresh directory under the system temp dir; it is removed at exit.
inline std::filesystem::path unique_temp_dir()
{
    static std::atomic<std::uint64_t> counter{0};
    auto const ticks = std::chrono::steady_clock::now().time_since_epoch().count();
    auto const path  = std::filesystem::temp_directory_path() /
                       ("pinghq_test_" + std::to_string(ticks) + "_" + std::to_string(counter.fetch_add(1)));
    std::filesystem::create_directories(path);
    test_util_detail::temp_dirs().push_back(path);
    test_util_detail::register_cleanup();
    return path;
}

inline std::string read_text(std::filesystem::path const & path)
{
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        throw std::runtime_error("cannot read " + path.string());
    }
    return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}
