// Copyright 2025-2026 Jens A. Koch.
// SPDX-License-Identifier: MIT
// This file is part of jakoch/pinghq.

#include "IncidentManager.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <ctime>
#include <exception>
#include <memory>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "core/config/Config.h"
#include "core/config/Service.h"
#include "core/db/SqliteDb.h"
#include "core/storage/Storage.h"

namespace
{

    constexpr std::size_t kMaxDescriptionLength  = 2000;
    constexpr std::size_t kMaxEventMessageLength = 500;
    constexpr std::string_view kWhitespace       = " \t\n\r\f\v";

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

    std::string trim(std::string_view value)
    {
        auto const first = value.find_first_not_of(kWhitespace);
        if (first == std::string_view::npos) {
            return {};
        }
        auto const last = value.find_last_not_of(kWhitespace);
        return std::string(value.substr(first, last - first + 1));
    }

    // UTC ISO-8601, whole seconds, e.g. 2026-11-29T12:00:00Z.
    std::string format_utc(std::time_t t)
    {
        std::tm utc{};
#ifdef _WIN32
        (void)gmtime_s(&utc, &t);
#else
        (void)gmtime_r(&t, &utc);
#endif
        std::array<char, 32> buffer{};
        (void)std::strftime(buffer.data(), buffer.size(), "%Y-%m-%dT%H:%M:%SZ", &utc);
        return {buffer.data()};
    }

    // effective maintenance = config flag OR active maintenance incident
    void recompute_maintenance(Service& svc)
    {
        svc.is_in_maintenance = svc.maintenance || svc.incident_maintenance;
    }

} // namespace

void IncidentManager::set_event_sink(EventSink sink)
{
    event_sink_ = std::move(sink);
}

void IncidentManager::emit(std::string_view event, int incident_id)
{
    if (!event_sink_) {
        return;
    }
    if (auto const snapshot = get(incident_id)) {
        event_sink_(event, *snapshot);
    }
}

IncidentManager::IncidentManager(SqliteDb& db, Storage& storage) : db_(db), storage_(storage)
{
}

IncidentManager::~IncidentManager()
{
    stop_periodic_cleanup();
}

void IncidentManager::ensure_schema()
{
    db_.exec(
        "CREATE TABLE IF NOT EXISTS incidents ("
        "id INTEGER PRIMARY KEY AUTOINCREMENT,"
        "service_id TEXT NOT NULL,"
        "status TEXT NOT NULL CHECK (status IN ('down', 'maintenance')),"
        "description TEXT NOT NULL DEFAULT '',"
        "opened_at TEXT NOT NULL,"
        "closed_at TEXT"
        ")");
    // SQLite enforces at most one open incident per service.
    db_.exec(
        "CREATE UNIQUE INDEX IF NOT EXISTS one_open_incident "
        "ON incidents(service_id) WHERE closed_at IS NULL");
    db_.exec(
        "CREATE TABLE IF NOT EXISTS incident_events ("
        "id INTEGER PRIMARY KEY AUTOINCREMENT,"
        "incident_id INTEGER NOT NULL,"
        "kind TEXT NOT NULL CHECK (kind IN ('flap_start', 'flap_stop')),"
        "message TEXT NOT NULL DEFAULT '',"
        "created_at TEXT NOT NULL"
        ")");
    db_.exec(
        "CREATE INDEX IF NOT EXISTS incident_events_by_incident "
        "ON incident_events(incident_id, id)");
    cleanup(); // startup: roll already-stored history
    start_periodic_cleanup();
}

void IncidentManager::set_retention(IncidentRetention retention)
{
    std::scoped_lock const lock(cleanup_mutex_);
    retention_ = retention;
}

void IncidentManager::start_periodic_cleanup()
{
    bool expected = false;
    if (!periodic_started_.compare_exchange_strong(expected, true)) {
        return; // already running
    }
    periodic_stop_.store(false, std::memory_order_release);

    int interval = 3600;
    {
        std::scoped_lock const lock(cleanup_mutex_);
        interval = retention_.cleanup_interval_seconds > 0 ? retention_.cleanup_interval_seconds : 3600;
    }

    periodic_thread_ = std::thread([this, interval] {
        std::unique_lock<std::mutex> lock(periodic_mutex_);
        while (!periodic_stop_.load(std::memory_order_acquire)) {
            bool const stop = periodic_cv_.wait_for(lock, std::chrono::seconds(interval), [this] {
                return periodic_stop_.load(std::memory_order_acquire);
            });
            if (stop || periodic_stop_.load(std::memory_order_acquire)) {
                break;
            }
            lock.unlock();
            try {
                cleanup();
            } catch (std::exception const & error) {
                // a transient DB error must not terminate the process from a thread
                (void)error;
            } catch (...) {
            }
            lock.lock();
        }
    });
}

void IncidentManager::stop_periodic_cleanup()
{
    periodic_stop_.store(true, std::memory_order_release);
    {
        std::scoped_lock const lock(periodic_mutex_);
    }
    periodic_cv_.notify_all();
    if (periodic_thread_.joinable()) {
        periodic_thread_.join();
    }
    periodic_started_.store(false, std::memory_order_release);
}

void IncidentManager::cleanup()
{
    std::scoped_lock const lock(cleanup_mutex_);

    auto delete_incident = [&](std::string const & id) {
        db_.execute("DELETE FROM incident_events WHERE incident_id = ?", {id});
        // re-check still-closed so a concurrent close can't lose an open incident
        db_.execute("DELETE FROM incidents WHERE id = ? AND closed_at IS NOT NULL", {id});
    };

    // 1. Age purge: closed strictly older than cutoff. boundary kept.
    if (retention_.incident_retention_days > 0) {
        auto const cutoff_seconds = std::chrono::seconds(86400LL * retention_.incident_retention_days);
        auto const now            = std::chrono::system_clock::now();
        auto const cutoff_time    = std::chrono::system_clock::to_time_t(now - cutoff_seconds);
        auto const cutoff         = format_utc(cutoff_time);
        auto const rows = db_.query("SELECT id FROM incidents WHERE closed_at IS NOT NULL AND closed_at < ?", {cutoff});
        for (auto const & row : rows) {
            if (!row.empty()) {
                delete_incident(row.at(0));
            }
        }
    }

    // 2. Cap purge: keep newest N closed by closed_at,id. open not counted.
    if (retention_.max_closed_incidents > 0) {
        auto const count_rows = db_.query("SELECT COUNT(*) FROM incidents WHERE closed_at IS NOT NULL", {});
        std::int64_t closed   = 0;
        if (!count_rows.empty() && !count_rows.at(0).empty()) {
            closed = std::stoll(count_rows.at(0).at(0));
        }
        if (closed > retention_.max_closed_incidents) {
            std::int64_t const excess = closed - retention_.max_closed_incidents;
            auto const rows           = db_.query(
                "SELECT id FROM incidents WHERE closed_at IS NOT NULL "
                "ORDER BY closed_at, id LIMIT ?",
                {std::to_string(excess)});
            for (auto const & row : rows) {
                if (!row.empty()) {
                    delete_incident(row.at(0));
                }
            }
        }
    }
}

void IncidentManager::reapply_open_incidents()
{
    auto const rows = db_.query("SELECT service_id, status FROM incidents WHERE closed_at IS NULL", {});
    for (auto const & row : rows) {
        if (row.size() < 2) {
            continue;
        }
        // Historical incidents for services no longer configured are ignored.
        for (auto const & svc : storage_.services_view()) {
            if (svc->id != row.at(0)) {
                continue;
            }
            std::scoped_lock const lock(svc->mutex);
            if (svc->status_before_incident.has_value()) {
                break; // override already applied
            }
            svc->status_before_incident = svc->status;
            if (row.at(1) == "maintenance") {
                svc->incident_maintenance = true;
            } else if (row.at(1) == "down") {
                svc->status               = ServiceStatus::Down;
                svc->incident_maintenance = false;
            }
            recompute_maintenance(*svc);
            break;
        }
    }
}

int IncidentManager::create(std::string const & service_id, std::string const & status, std::string const & description)
{
    if (status != "down" && status != "maintenance") {
        throw IncidentError("invalid incident status: " + status);
    }

    auto const & services = storage_.services_view();
    auto const it         = std::ranges::find_if(services, [&service_id](std::shared_ptr<Service> const & svc) {
        return svc->id == service_id;
    });
    std::shared_ptr<Service> const target = it != services.end() ? *it : nullptr;
    if (!target) {
        throw IncidentError("unknown service id: " + service_id);
    }

    std::string const text = trim(description);
    if (text.size() > kMaxDescriptionLength) {
        throw IncidentError("incident description exceeds 2000 characters");
    }

    int id = 0;
    {
        // The duplicate check, the insert and the id read-back are one unit:
        // no other statement on this connection can interleave (ASVS V2.3.3).
        SqliteDb::Transaction tx(db_);
        // Translate a duplicate into IncidentError rather than leaking a SQLite
        // constraint violation; the partial unique index remains the real guard.
        if (!tx.query("SELECT id FROM incidents WHERE service_id = ? AND closed_at IS NULL", {service_id}).empty()) {
            throw IncidentError("service already has an open incident: " + service_id);
        }
        try {
            tx.execute(
                "INSERT INTO incidents (service_id, status, description, opened_at) "
                "VALUES (?, ?, ?, ?)",
                {service_id, status, text, utc_timestamp()});
        } catch (std::runtime_error const & error) {
            throw IncidentError(std::string("cannot create incident: ") + error.what());
        }
        // Re-read the open incident id after insert rather than trusting
        // last_insert_rowid(): a concurrent incident_events insert on this
        // shared connection would otherwise return the event row's id.
        auto const ids = tx.query("SELECT id FROM incidents WHERE service_id = ? AND closed_at IS NULL", {service_id});
        if (ids.empty() || ids.at(0).empty()) {
            throw IncidentError("cannot determine incident id");
        }
        id = std::stoi(ids.at(0).at(0));
        tx.commit();
    }

    {
        std::scoped_lock const lock(target->mutex);
        if (!target->status_before_incident.has_value()) {
            target->status_before_incident = target->status;
        }
        if (status == "maintenance") {
            target->incident_maintenance = true;
        } else {
            target->status               = ServiceStatus::Down;
            target->incident_maintenance = false;
        }
        recompute_maintenance(*target);
    }
    storage_.touch(); // incident override changed visible status
    emit("incident.created", id);
    return id;
}

bool IncidentManager::append_event(
    std::string const & service_id, std::string const & kind, std::string const & message)
{
    if (kind != "flap_start" && kind != "flap_stop") {
        throw IncidentError("invalid incident event kind: " + kind);
    }

    auto const rows = db_.query("SELECT id FROM incidents WHERE service_id = ? AND closed_at IS NULL", {service_id});
    if (rows.empty() || rows.at(0).empty()) {
        return false; // no open incident: nothing to append to
    }

    std::string text = trim(message);
    if (text.size() > kMaxEventMessageLength) {
        // Truncate at a UTF-8 codepoint boundary so output stays valid UTF-8.
        std::size_t cut = kMaxEventMessageLength;
        while (cut > 0 && (static_cast<unsigned char>(text.at(cut)) & 0xC0) == 0x80) {
            --cut;
        }
        text.resize(cut);
    }

    db_.execute(
        "INSERT INTO incident_events (incident_id, kind, message, created_at) "
        "VALUES (?, ?, ?, ?)",
        {rows.at(0).at(0), kind, text, utc_timestamp()});
    return true;
}

bool IncidentManager::close(int id)
{
    if (id <= 0) {
        return false;
    }
    std::string const key = std::to_string(id);

    // Serialize the whole check->update->restore against concurrent close()
    // and cleanup() on the shared connection; exactly one caller can win.
    {
        std::scoped_lock const lock(cleanup_mutex_);
        SqliteDb::Transaction tx(db_);
        auto const rows = tx.query("SELECT service_id, closed_at FROM incidents WHERE id = ?", {key});
        if (rows.empty() || rows.at(0).size() < 2 || !rows.at(0).at(1).empty()) {
            return false; // already closed / unknown / lost the race
        }

        tx.execute(
            "UPDATE incidents SET closed_at = ? "
            "WHERE id = ? AND closed_at IS NULL",
            {utc_timestamp(), key});
        tx.commit();

        for (auto const & svc : storage_.services_view()) {
            if (svc->id != rows.at(0).at(0)) {
                continue;
            }
            std::scoped_lock const svc_lock(svc->mutex);
            svc->status = svc->status_before_incident.value_or(ServiceStatus::Unknown);
            svc->status_before_incident.reset();
            svc->incident_maintenance = false; // clear incident part only; config maintenance stays
            recompute_maintenance(*svc);
            break;
        }
    }

    storage_.touch(); // incident override reverted
    emit("incident.closed", id);

    // cleanup() takes cleanup_mutex_ itself; run it after releasing the lock,
    // and never let a retention hiccup turn a successful close into a throw.
    try {
        cleanup(); // an incident just became closed history
    } catch (...) {
    }
    return true;
}

std::optional<IncidentSnapshot> IncidentManager::get(int id) const
{
    std::string const key = std::to_string(id);

    auto const rows = db_.query(
        "SELECT id, service_id, status, description, opened_at, closed_at "
        "FROM incidents WHERE id = ?",
        {key});
    if (rows.empty() || rows.at(0).size() < 6) {
        return std::nullopt;
    }

    auto const & row = rows.at(0);
    IncidentSnapshot incident;
    incident.id          = std::stoi(row.at(0));
    incident.service_id  = row.at(1);
    incident.status      = row.at(2);
    incident.description = row.at(3);
    incident.opened_at   = row.at(4);
    incident.closed_at   = row.at(5);

    auto const events = db_.query(
        "SELECT id, incident_id, kind, message, created_at "
        "FROM incident_events WHERE incident_id = ? ORDER BY id",
        {row.at(0)});
    for (auto const & ev : events) {
        if (ev.size() < 5) {
            continue;
        }
        IncidentEvent event;
        event.id          = std::stoi(ev.at(0));
        event.incident_id = std::stoi(ev.at(1));
        event.kind        = ev.at(2);
        event.message     = ev.at(3);
        event.created_at  = ev.at(4);
        incident.events.push_back(std::move(event));
    }

    return incident;
}

bool IncidentManager::update(int id, std::optional<std::string> const & description)
{
    if (id <= 0) {
        return false;
    }
    std::string const key = std::to_string(id);

    // Nothing to change: just report whether the incident exists.
    if (!description.has_value()) {
        return !db_.query("SELECT id FROM incidents WHERE id = ?", {key}).empty();
    }

    std::string const text = trim(*description);
    if (text.size() > kMaxDescriptionLength) {
        throw IncidentError("incident description exceeds 2000 characters");
    }

    if (db_.query("SELECT id FROM incidents WHERE id = ?", {key}).empty()) {
        return false; // no such incident
    }

    db_.execute("UPDATE incidents SET description=? WHERE id=?", {text, key});
    emit("incident.updated", id);
    return true;
}

std::vector<IncidentSnapshot> IncidentManager::list(bool open_only) const
{
    auto const rows = db_.query(
        open_only ? "SELECT id, service_id, status, description, opened_at, closed_at "
                    "FROM incidents WHERE closed_at IS NULL ORDER BY id DESC" :
                    "SELECT id, service_id, status, description, opened_at, closed_at "
                    "FROM incidents ORDER BY id DESC",
        {});

    std::vector<IncidentSnapshot> incidents;
    incidents.reserve(rows.size());
    for (auto const & row : rows) {
        if (row.size() < 6) {
            continue;
        }
        IncidentSnapshot incident;
        incident.id          = std::stoi(row.at(0));
        incident.service_id  = row.at(1);
        incident.status      = row.at(2);
        incident.description = row.at(3);
        incident.opened_at   = row.at(4);
        incident.closed_at   = row.at(5);

        auto const events = db_.query(
            "SELECT id, incident_id, kind, message, created_at "
            "FROM incident_events WHERE incident_id = ? ORDER BY id",
            {row.at(0)});
        for (auto const & ev : events) {
            if (ev.size() < 5) {
                continue;
            }
            IncidentEvent event;
            event.id          = std::stoi(ev.at(0));
            event.incident_id = std::stoi(ev.at(1));
            event.kind        = ev.at(2);
            event.message     = ev.at(3);
            event.created_at  = ev.at(4);
            incident.events.push_back(std::move(event));
        }

        incidents.push_back(std::move(incident));
    }
    return incidents;
}
