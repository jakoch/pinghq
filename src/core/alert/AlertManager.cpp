// Copyright 2026 Jens A. Koch.
// SPDX-License-Identifier: MIT
// This file is part of jakoch/pinghq.

#include "AlertManager.h"

#include <chrono>
#include <cmath>
#include <cstddef>
#include <exception>
#include <filesystem>
#include <iomanip>
#include <iostream>
#include <limits>
#include <locale>
#include <mutex>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>

#include "core/alert/AlertTransport.h"
#include "core/config/Config.h"
#include "core/log/SecurityLog.h"

namespace
{

    constexpr std::size_t kQueueCapacity = 128;
    constexpr auto kRetryDelay           = std::chrono::seconds(1);

    std::string json_string(std::string_view value)
    {
        std::string out = "\"";
        for (char const ch : value) {
            auto const c = static_cast<unsigned char>(ch);
            switch (c) {
            case '"':
                out += "\\\"";
                break;
            case '\\':
                out += "\\\\";
                break;
            case '\b':
                out += "\\b";
                break;
            case '\f':
                out += "\\f";
                break;
            case '\n':
                out += "\\n";
                break;
            case '\r':
                out += "\\r";
                break;
            case '\t':
                out += "\\t";
                break;
            default:
                if (c < 0x20) {
                    constexpr std::string_view kHex = "0123456789abcdef";
                    out += "\\u00";
                    out += kHex.at(c >> 4U);
                    out += kHex.at(c & 0x0fU);
                } else {
                    out += ch;
                }
                break;
            }
        }
        out += '"';
        return out;
    }

    std::string format_latency(double const value)
    {
        if (!std::isfinite(value)) {
            return "0.0";
        }
        std::ostringstream out;
        out.imbue(std::locale::classic());
        out << std::setprecision(std::numeric_limits<double>::max_digits10) << value;
        return out.str();
    }

    // Dynamic alert text must never be able to start a new mail header. Replace
    // CR/LF and every other control byte by a space; UTF-8 bytes are preserved.
    std::string sanitize_text(std::string_view const value)
    {
        std::string out;
        out.reserve(value.size());
        for (char const ch : value) {
            auto const c = static_cast<unsigned char>(ch);
            out += (c < 0x20 || c == 0x7f) ? ' ' : ch;
        }
        return out;
    }

    // Kind name used in JSON payload and mail body.
    std::string kind_name(AlertEventKind kind)
    {
        switch (kind) {
        case AlertEventKind::FlapStart:
            return "flap_start";
        case AlertEventKind::FlapStop:
            return "flap_stop";
        case AlertEventKind::Transition:
            break;
        }
        return "transition";
    }

    std::string build_payload(AlertEvent const & event)
    {
        std::string payload = "{";
        payload += "\"service_id\": " + json_string(event.service_id) + ", ";
        payload += "\"service_name\": " + json_string(event.service_name) + ", ";
        payload += "\"previous_state\": " + json_string(event.previous_state) + ", ";
        payload += "\"current_state\": " + json_string(event.current_state) + ", ";
        payload += "\"error_message\": " + json_string(event.error_message) + ", ";
        payload += "\"latency_ms\": " + format_latency(event.latency_ms) + ", ";
        payload += "\"timestamp\": " + json_string(event.timestamp) + ", ";
        payload += "\"kind\": " + json_string(kind_name(event.kind)) + ", ";
        payload += "\"transition_count\": " + std::to_string(event.transition_count) + ", ";
        payload += "\"window_seconds\": " + std::to_string(event.window_seconds) + ", ";
        payload += "\"episode_seconds\": " + std::to_string(event.episode_seconds);
        payload += "}";
        return payload;
    }

} // namespace

AlertManager::AlertManager(
    AlertConfig config, [[maybe_unused]] std::filesystem::path const & data_dir, AlertTransport transport) :
    config_(std::move(config)), transport_(std::move(transport))
{
}

AlertManager::~AlertManager()
{
    stop();
}

void AlertManager::enqueue(AlertEvent event)
{
    bool dropped = false;
    {
        std::scoped_lock const lock(mutex_);
        if (stop_.load()) {
            return; // shutdown is in progress; nothing would consume this event
        }
        if (queue_.size() >= kQueueCapacity) {
            dropped = true;
        } else {
            queue_.push(std::move(event));
        }
    }
    if (dropped) {
        std::cerr << "alert queue full; dropping newest event for service " << sanitize_log_field(event.service_id)
                  << "\n";
    } else {
        cv_.notify_one();
    }
}

void AlertManager::start()
{
    std::scoped_lock const lock(lifecycle_mutex_);
    if (started_ || stop_.load()) {
        return;
    }
    started_ = true;
    worker_  = std::thread([this] {
        worker_loop();
    });
}

void AlertManager::stop()
{
    std::scoped_lock const lock(lifecycle_mutex_);
    {
        // Set the flag under the queue mutex so a worker about to wait cannot
        // miss the notification.
        std::scoped_lock const queue_lock(mutex_);
        stop_.store(true);
    }
    cv_.notify_all();
    if (worker_.joinable()) {
        worker_.join();
    }
}

void AlertManager::worker_loop()
{
    for (;;) {
        AlertEvent event;
        {
            std::unique_lock<std::mutex> lock(mutex_);
            cv_.wait(lock, [this] {
                return stop_.load() || !queue_.empty();
            });
            if (queue_.empty()) {
                if (stop_.load()) {
                    break;
                }
                continue;
            }
            event = std::move(queue_.front());
            queue_.pop();
        }
        deliver_with_retries(event);
    }

    // Shutdown drains everything still queued, with one attempt per event.
    for (;;) {
        AlertEvent event;
        {
            std::scoped_lock const lock(mutex_);
            if (queue_.empty()) {
                break;
            }
            event = std::move(queue_.front());
            queue_.pop();
        }
        (void)deliver(event);
    }
}

void AlertManager::deliver_with_retries(AlertEvent const & event)
{
    int const max_attempts = 1 + (config_.max_retries > 0 ? config_.max_retries : 0);
    int attempts           = 0;
    while (attempts < max_attempts) {
        // Always make the first attempt, even if stop() arrived while the event
        // was queued: shutdown drains with one attempt per pending event.
        if (attempts > 0 && stop_.load()) {
            return; // retries are skipped once shutdown starts
        }
        ++attempts;
        if (deliver(event) || attempts >= max_attempts || stop_.load()) {
            return;
        }
        std::unique_lock<std::mutex> lock(mutex_);
        cv_.wait_for(lock, kRetryDelay, [this] {
            return stop_.load();
        });
        if (stop_.load()) {
            return; // interrupted shutdown: no further retries
        }
    }
}

std::string AlertManager::build_mail(AlertEvent const & event) const
{
    // Bound the complete Subject line, including the "Subject: " label, at 200
    // characters so a long service name cannot overflow mail software limits.
    constexpr std::size_t kSubjectLineLimit = 200;
    std::string const label                 = "Subject: ";
    // Flap start/stop uses "flapping"/"stabilized" instead of the raw state.
    std::string state = sanitize_text(event.current_state);
    if (event.kind == AlertEventKind::FlapStart) {
        state = "flapping";
    } else if (event.kind == AlertEventKind::FlapStop) {
        state = "stabilized";
    }
    std::string subject = "[pinghq] " + sanitize_text(event.service_name) + " " + state;
    if (label.size() + subject.size() > kSubjectLineLimit) {
        subject.resize(kSubjectLineLimit - label.size());
        // The byte cut may land inside a multibyte UTF-8 codepoint. Walk back
        // over trailing continuation bytes to find the final codepoint's lead
        // byte. Trim only when fewer continuation bytes survived than that lead
        // byte requires; a cut exactly on a codepoint boundary leaves the tail
        // untouched.
        std::size_t start_pos = subject.size();
        while (start_pos > 0 && (static_cast<unsigned char>(subject.at(start_pos - 1)) & 0xC0) == 0x80) {
            --start_pos;
        }
        if (start_pos > 0) {
            --start_pos; // index of the final codepoint's lead byte
            auto const lead      = static_cast<unsigned char>(subject.at(start_pos));
            std::size_t expected = 0;
            if ((lead & 0xE0) == 0xC0) {
                expected = 1;
            } else if ((lead & 0xF0) == 0xE0) {
                expected = 2;
            } else if ((lead & 0xF8) == 0xF0) {
                expected = 3;
            }
            if (expected > 0 && subject.size() - start_pos - 1 < expected) {
                subject.resize(start_pos);
            }
        }
    }

    std::string mail;
    mail += "From: " + config_.email.from + "\r\n";
    mail += "To: " + config_.email.to + "\r\n";
    mail += label + subject + "\r\n";
    mail += "Content-Type: text/plain; charset=utf-8\r\n";
    mail += "\r\n";
    mail += "service_id: " + sanitize_text(event.service_id) + "\r\n";
    mail += "previous_state: " + sanitize_text(event.previous_state) + "\r\n";
    mail += "current_state: " + sanitize_text(event.current_state) + "\r\n";
    mail += "error_message: " + sanitize_text(event.error_message) + "\r\n";
    mail += "latency_ms: " + format_latency(event.latency_ms) + "\r\n";
    mail += "timestamp: " + sanitize_text(event.timestamp) + "\r\n";
    mail += "kind: " + sanitize_text(kind_name(event.kind)) + "\r\n";
    mail += "transition_count: " + std::to_string(event.transition_count) + "\r\n";
    mail += "window_seconds: " + std::to_string(event.window_seconds) + "\r\n";
    mail += "episode_seconds: " + std::to_string(event.episode_seconds) + "\r\n";
    return mail;
}

bool AlertManager::deliver(AlertEvent const & event)
{
    try {
        bool all_succeeded = true;
        if (!config_.webhook_url.empty()) {
            DeliveryResult const delivered =
                transport_.webhook(config_.webhook_url, build_payload(event), config_.timeout_seconds);
            if (!delivered.ok) {
                std::cerr << "alert webhook delivery failed for service " << sanitize_log_field(event.service_id)
                          << ": " << sanitize_log_field(delivered.error_message) << "\n";
                all_succeeded = false;
            }
        }
        if (config_.email.enabled) {
            DeliveryResult const delivered =
                transport_.email(config_.email, build_mail(event), config_.timeout_seconds);
            if (!delivered.ok) {
                std::cerr << "alert email delivery failed for service " << sanitize_log_field(event.service_id) << ": "
                          << sanitize_log_field(delivered.error_message) << "\n";
                all_succeeded = false;
            }
        }
        return all_succeeded;
    } catch (std::exception const & error) {
        std::cerr << "alert delivery failed for service " << sanitize_log_field(event.service_id) << ": "
                  << sanitize_log_field(error.what()) << "\n";
        return false;
    }
}
