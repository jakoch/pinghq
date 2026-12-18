// Copyright 2026 Jens A. Koch.
// SPDX-License-Identifier: MIT
// This file is part of jakoch/pinghq.

#pragma once

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>

#include "core/alert/AlertManager.h"
#include "core/alert/FlapDetector.h"
#include "core/config/Config.h"
#include "core/history/CheckHistoryStore.h"
#include "core/queue/TaskQueue.h"
#include "core/scheduler/Scheduler.h"
#include "core/status/StatusRenderer.h"
#include "core/storage/Storage.h"
#include "core/web/WebServer.h"

// Owns the check/queue/scheduler pipeline and keeps the status reports on disk
// current. One instance drives one run: start() blocks until a stop is
// requested or config.max_cycles check batches have been rendered.
class MonitorEngine
{
    public:
        MonitorEngine();
        ~MonitorEngine();

        MonitorEngine(MonitorEngine const &)            = delete;
        MonitorEngine& operator=(MonitorEngine const &) = delete;

        void start(Config const & config);
        void stop();

        // Async-signal-safe stop request for external signal handlers: this only
        // stores into an atomic flag; the engine notices it on its next timed
        // wake-up (at most 100 ms later). Unlike stop() it never locks or notifies.
        static void request_stop() noexcept;

        // Assigned listening port while an engine-owned server is running, or 0
        // when the web server is disabled or already stopped.
        uint16_t web_port() const noexcept;

        // Clears a pending external stop request. request_stop() is sticky by
        // design so a signal arriving during startup is never lost; embedders
        // that want to run the engine again must reset it explicitly.
        static void clear_stop_request() noexcept;

    private:
        bool should_stop() const noexcept;
        void wait_for_wakeup();
        void shutdown();

        Storage storage_;
        // Declared after storage_ so it is destroyed (and stopped) before it.
        std::optional<WebServer> web_;
        TaskQueue queue_;
        Scheduler scheduler_;
        StatusRenderer renderer_;
        // Only constructed when alerts are enabled; reset in shutdown() before the
        // final render so every detected event is drained first.
        std::optional<AlertManager> alerts_;
        std::unordered_map<std::string, std::string> last_alert_state_;
        FlapDetector flap_detector_;
        std::unique_ptr<CheckHistoryStore> history_;

        std::atomic<bool> stop_{false};
        // Published independently of web_ so cross-thread port discovery never
        // touches the (non-atomic, engine-owned) optional.
        std::atomic<uint16_t> web_port_{0};
        static std::atomic<bool> external_stop_;
        std::mutex mutex_;
        std::condition_variable cv_;
};
