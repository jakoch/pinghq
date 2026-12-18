// Copyright 2026 Jens A. Koch.
// SPDX-License-Identifier: MIT
// This file is part of jakoch/pinghq.

#include "MonitorEngine.h"

#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <ctime>
#include <filesystem>
#include <memory>
#include <mutex>
#include <string>
#include <utility>

#include "core/alert/AlertDetector.h"
#include "core/alert/AlertManager.h"
#include "core/alert/AlertTransport.h"
#include "core/alert/FlapDetector.h"
#include "core/config/Config.h"
#include "core/config/Service.h"

namespace
{

    // The queue and storage have no completion signal of their own. Poll the
    // revision counter on a short timed wait instead of busy-waiting.
    constexpr auto kWakeupInterval = std::chrono::milliseconds(100);

    std::string status_text(ServiceStatus status)
    {
        switch (status) {
        case ServiceStatus::Up:
            return "up";
        case ServiceStatus::Down:
            return "down";
        case ServiceStatus::Unknown:
            break;
        }
        return "unknown";
    }

    // UTC ISO-8601, whole seconds, e.g. 2026-11-29T12:00:00Z.
    std::string utc_timestamp()
    {
        std::time_t const now = std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
        std::tm utc{};
#ifdef _WIN32
        (void)gmtime_s(&utc, &now);
#else
        (void)gmtime_r(&now, &utc);
#endif
        std::array<char, 32> buffer{};
        (void)std::strftime(buffer.data(), buffer.size(), "%Y-%m-%dT%H:%M:%SZ", &utc);
        return {buffer.data()};
    }

    std::string flap_message(FlapUpdate const & update)
    {
        std::string const state = status_text(update.status);
        if (update.kind == FlapUpdateKind::Started) {
            return "Flapping started: " + std::to_string(update.transition_count) + " transitions in " +
                   std::to_string(update.window_seconds) + "s while " + state;
        }
        return "Service stabilized after " + std::to_string(update.episode_seconds) + "s while " + state;
    }

    AlertEvent make_flap_alert(FlapUpdate const & update)
    {
        AlertEvent event;
        event.service_id    = update.service_id;
        event.service_name  = update.service_name;
        event.error_message = update.error_message;
        event.latency_ms    = update.latency_ms;
        event.timestamp     = utc_timestamp();
        event.kind = update.kind == FlapUpdateKind::Started ? AlertEventKind::FlapStart : AlertEventKind::FlapStop;
        event.transition_count = update.transition_count;
        event.window_seconds   = update.window_seconds;
        event.episode_seconds  = update.episode_seconds;
        // Keep state fields sane: flap alerts describe current vs previous.
        event.previous_state = status_text(update.previous_status);
        event.current_state  = status_text(update.status);
        return event;
    }

} // namespace

std::atomic<bool> MonitorEngine::external_stop_{false};

MonitorEngine::MonitorEngine() : queue_(storage_)
{
}

MonitorEngine::~MonitorEngine()
{
    stop();
    shutdown();
}

void MonitorEngine::request_stop() noexcept
{
    external_stop_.store(true, std::memory_order_release);
}

void MonitorEngine::clear_stop_request() noexcept
{
    external_stop_.store(false, std::memory_order_release);
}

uint16_t MonitorEngine::web_port() const noexcept
{
    return web_port_.load(std::memory_order_acquire);
}

void MonitorEngine::stop()
{
    {
        // Store under the mutex the waiter uses for its predicate, so a stop
        // cannot slip between the predicate check and waiter registration.
        std::scoped_lock const lock(mutex_);
        stop_.store(true, std::memory_order_release);
    }
    cv_.notify_all();
}

bool MonitorEngine::should_stop() const noexcept
{
    return stop_.load(std::memory_order_acquire) || external_stop_.load(std::memory_order_acquire);
}

void MonitorEngine::wait_for_wakeup()
{
    std::unique_lock<std::mutex> lock(mutex_);
    (void)cv_.wait_for(lock, kWakeupInterval, [this] {
        return should_stop();
    });
}

void MonitorEngine::shutdown()
{
    // Take the HTTP surface down first: no request may observe producers
    // being quiesced or the final report being written mid-flight.
    if (web_) {
        web_->stop();
        web_port_.store(0, std::memory_order_release);
        web_.reset();
    }
    scheduler_.stop();
    queue_.stop_workers();
    // no producers left; detach + stop history periodic before its db closes
    queue_.set_history(nullptr);
    if (history_) {
        history_->stop_periodic_cleanup();
        history_.reset();
    }
    // Stop and drain delivery before start() writes the final report.
    if (alerts_) {
        alerts_->stop();
        alerts_.reset();
    }
}

void MonitorEngine::start(Config const & config)
{
    stop_.store(false, std::memory_order_release);
    // external_stop_ is deliberately NOT reset here: a signal delivered while
    // config was being loaded must still stop this run.

    storage_.set_services(config.services);
    last_alert_state_.clear();
    // Flap state is in-memory and resets on engine start, even if a caller
    // reuses already-marked Service objects.
    for (auto const & svc : storage_.services_view()) {
        if (!svc) {
            continue;
        }
        std::scoped_lock const lock(svc->mutex);
        svc->is_flapping           = false;
        svc->flap_transition_count = 0;
        svc->flap_started_at.reset();
    }
    flap_detector_.configure(config.flap);
    alerts_.reset(); // a previous run may have left a stopped manager behind
    if (config.alerts.enabled) {
        alerts_.emplace(config.alerts, config.data_dir, AlertTransport::native());
        alerts_->start();
    }
    // persistent per-check history; separate db, independent of web/incidents;
    // a history failure must not kill monitoring.
    try {
        std::filesystem::create_directories(config.data_dir);
        history_ = std::make_unique<CheckHistoryStore>(std::filesystem::path(config.data_dir) / "check_history.db");
        history_->set_retention(config.history);
        history_->ensure_schema();
        queue_.set_history(history_.get());
    } catch (...) {
        queue_.set_history(nullptr);
        history_.reset();
    }

    queue_.start_workers(config.worker_threads);
    scheduler_.start(storage_.services_view(), queue_);

    if (config.web.enabled) {
        web_.emplace(storage_);
        try {
            web_->start(config);
            web_port_.store(web_->port(), std::memory_order_release);
        } catch (...) {
            shutdown();
            throw;
        }
    }

    std::uint64_t last_rendered_revision = storage_.revision();

    try {
        int completed_cycles = 0;
        while (!should_stop() && (!config.max_cycles.has_value() || completed_cycles < *config.max_cycles)) {
            wait_for_wakeup();
            if (should_stop()) {
                break;
            }

            // Flap detection runs on every wake, independently of alerts:
            // observe check-driven transitions, update visible flap state,
            // emit one start/stop per episode, append timeline events.
            auto const now = std::chrono::steady_clock::now();
            for (auto const & update : flap_detector_.observe(storage_.snapshot(), now)) {
                bool const active = update.kind != FlapUpdateKind::Stopped;
                storage_.set_flap_state(update.service_id, active, active ? update.transition_count : 0);
                if (update.kind == FlapUpdateKind::Transition) {
                    continue; // count refresh only; no notification or timeline event
                }
                if (web_) {
                    web_->record_flap_event(
                        update.service_id,
                        update.kind == FlapUpdateKind::Started ? "flap_start" : "flap_stop",
                        flap_message(update));
                }
                if (alerts_) {
                    alerts_->enqueue(make_flap_alert(update));
                }
            }

            // Each observed revision jump represents one batch of check
            // results committed by the workers. Render once per batch.
            auto const revision = storage_.revision();
            if (revision != last_rendered_revision) {
                last_rendered_revision = revision;
                renderer_.write_reports(storage_, config);
                ++completed_cycles;
            } else if (config.services.empty()) {
                // With no services nothing is ever enqueued, so the revision
                // cannot change. Count each wake-up as a cycle so a bounded
                // run still terminates; the final render writes both reports.
                ++completed_cycles;
            }

            // Alerts are independent of revisions: incident create/close changes
            // status and maintenance without a render, so detect on every wake.
            if (alerts_) {
                for (auto& event : detect_transitions(storage_, last_alert_state_, config.alerts)) {
                    bool const maintenance =
                        event.previous_state == "maintenance" || event.current_state == "maintenance";
                    // flap_start/flap_stop replaces the transition storm;
                    // maintenance alerts are never suppressed.
                    if (!maintenance && flap_detector_.is_flapping(event.service_id)) {
                        continue;
                    }
                    alerts_->enqueue(std::move(event));
                }
            }
        }
    } catch (...) {
        shutdown();
        throw;
    }

    // Quiesce the producers/workers first so the final snapshot is complete.
    shutdown();
    renderer_.write_reports(storage_, config);
}
