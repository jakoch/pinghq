// Copyright 2026 Jens A. Koch.
// SPDX-License-Identifier: MIT
// This file is part of jakoch/pinghq.

#include "main.h"

#include <atomic>
#include <chrono>
#include <csignal>
#include <cstddef>
#include <exception>
#include <filesystem>
#include <iostream>
#include <span>
#include <stop_token>
#include <string>
#include <thread>
#include <vector>

#include "app/cli.h"
#include "core/config/Config.h"
#include "core/monitor/MonitorEngine.h"
#include "core/web/HealthProbe.h"

namespace
{

    static_assert(std::atomic<bool>::is_always_lock_free, "the signal handler requires a lock-free atomic flag");

    std::atomic<bool> g_stop_requested{false};

} // namespace

// Async-signal-safe: only a lock-free atomic store, no library calls.
extern "C" void handle_stop_signal(int /*unused*/) // NOLINT(readability/casting): extern "C", not a cast
{
    g_stop_requested.store(true, std::memory_order_relaxed);
}

int main(int argc, char* argv[])
{
    std::vector<std::string> args;
    {
        auto const arg_views = std::span(argv, static_cast<std::size_t>(argc));
        auto const rest      = arg_views.subspan(1); // requires argc >= 1
        args.assign(rest.begin(), rest.end());
    }

    // Help and healthcheck are answered before anything else, including the
    // signal handlers: the healthcheck is a short-lived probe process that must
    // never start the engine.
    if (auto const help = cli_help_output(args)) {
        std::cout << *help;
        return 0;
    }
    if (auto const url = cli_healthcheck_url(args)) {
        bool const healthy = probe_http_ok(*url, std::chrono::milliseconds(3000));
        if (!healthy) {
            std::cerr << "healthcheck failed: " << *url << '\n';
        }
        return healthy ? 0 : 1;
    }

    if (auto const version_output = cli_version_output(args)) {
        std::cout << *version_output << '\n';
        return 0;
    }

    // Without these handlers Ctrl-C/SIGTERM would terminate without a graceful
    // engine stop; report if the platform refuses to install them.
    if (std::signal(SIGINT, handle_stop_signal) == SIG_ERR || std::signal(SIGTERM, handle_stop_signal) == SIG_ERR) {
        std::cerr << "warning: could not install the stop signal handlers\n";
    }

    try {
        std::filesystem::path const config_path = cli_config_path(args);
        if (ensure_config_exists(config_path)) {
            std::cerr << "created default config at " << config_path.string()
                      << " (no services yet; add services to enable monitoring; "
                         "see config.example.json for a full reference)\n";
        }
        Config const config = load_config(config_path);

        // The handler only sets the atomic flag; this watcher calls the
        // engine's stop hook off the signal-handler path.
        std::jthread const stop_watcher([](std::stop_token const & token) {
            while (!token.stop_requested()) {
                if (g_stop_requested.load(std::memory_order_relaxed)) {
                    MonitorEngine::request_stop();
                    return;
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(25));
            }
        });

        MonitorEngine engine;
        engine.start(config);
    } catch (ConfigError const & error) {
        std::cerr << error.what() << '\n';
        return 1;
    } catch (std::exception const & error) {
        std::cerr << error.what() << '\n';
        return 1;
    }

    return 0;
}
