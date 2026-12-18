// Copyright 2026 Jens A. Koch.
// SPDX-License-Identifier: MIT
// This file is part of jakoch/pinghq.

#pragma once

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <filesystem>
#include <mutex>
#include <queue>
#include <string>
#include <thread>

#include "core/alert/AlertTransport.h"
#include "core/config/Config.h"

enum class AlertEventKind : std::uint8_t
{
    Transition,
    FlapStart,
    FlapStop
};

// Plain, copyable description of one service status transition.
struct AlertEvent
{
        std::string service_id;
        std::string service_name;
        std::string previous_state;
        std::string current_state;
        std::string error_message;
        double latency_ms = 0.0;
        std::string timestamp;
        // Flap events default to Transition; flap_start/flap_stop replace the
        // in-between transition alerts for one episode.
        AlertEventKind kind  = AlertEventKind::Transition;
        int transition_count = 0;
        int window_seconds   = 0;
        int episode_seconds  = 0;
};

// Owns a bounded queue of alerts and a single delivery thread. Delivery goes
// through an injected AlertTransport, so tests never touch the network.
class AlertManager
{
    public:
        AlertManager(AlertConfig config, std::filesystem::path const & data_dir, AlertTransport transport);
        ~AlertManager();

        AlertManager(AlertManager const &)            = delete;
        AlertManager& operator=(AlertManager const &) = delete;

        // Never blocks: on a full queue the newest event is dropped with a warning.
        void enqueue(AlertEvent event);
        void start();
        // Stops the worker, drains pending events with one attempt each and joins.
        void stop();

    private:
        void worker_loop();
        void deliver_with_retries(AlertEvent const & event);
        bool deliver(AlertEvent const & event);

        std::string build_mail(AlertEvent const & event) const;

        AlertConfig config_;
        AlertTransport transport_;

        std::mutex mutex_;
        std::condition_variable cv_;
        std::queue<AlertEvent> queue_;
        std::atomic<bool> stop_{false};

        // Serializes start()/stop() so the worker thread is joined at most once.
        std::mutex lifecycle_mutex_;
        bool started_ = false;
        std::thread worker_;
};
