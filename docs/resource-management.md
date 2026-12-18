# Resource management

Every external system, thread and bounded resource pinghq uses, with its limit,
timeout, behaviour at the limit, and how it is released. Covers ASVS V13.1
work items (#178, #179) in `asvs-security.md`.

## External systems and resources

| Resource | Concurrency / limit | Timeout | At the limit or on failure | Release |
|---|---|---|---|---|
| `pinghq.db` (SQLite) | One connection, mutex-serialized; write transactions hold the lock | 5 s busy timeout | Statement throws; the caller returns 500 or disables the feature | Closed with the owning manager |
| `check_history.db` (SQLite) | One connection, one writer thread; 4096-row buffer; 128-row / 50 ms batches; WAL | 5 s busy timeout | Producers block while the buffer is full; a writer error is latched, logged once, and producers are released | Drained and joined on shutdown |
| HTTP server (Mongoose) | One event thread; 8 KiB form bodies; 128 OIDC states; 64 pending OIDC jobs; 2 OIDC workers | OIDC requests 10 s | `413` oversized body, `503` too many pending OIDC jobs, expired states purged | Per request |
| SSE connections | 500 global, 100 per IP; 1024 pending events; 1 MiB send buffer | Heartbeat interval | `503` when connection limits are hit; pending frames dropped when the queue is full | Connection close |
| Outbound OIDC HTTP (Mongoose client over TLS) | One connection per request | 10 s deadline | Login reports `502` | `Connection: close` |
| Alert delivery (libcurl) | Queue of 128; one delivery thread | `alerts.timeout_seconds` (10 s default) | Newest event dropped when the queue is full (logged); retries `alerts.max_retries` (2) | One curl handle per attempt |
| Check worker pool | `worker_threads` (2 by default); unbounded task queue | Per-check `timeout_seconds` | Checks wait in the queue; the scheduler produces at most one task per due service per interval | Workers stopped and joined on shutdown |
| Scheduler | One thread | Per-service interval | - | Stopped and joined on shutdown |
| Periodic cleanup | One thread per store | Hourly default | Errors ignored (retention must not kill the service) | Stopped and joined on shutdown |
| Config file writes | Guarded by a mutex; temp file + fsync + rename | - | The write fails and the in-memory config is left unchanged | Temp and backup files in the data dir |

## Notes

- All limits are compile-time constants except `worker_threads`,
  `alerts.timeout_seconds` / `max_retries`, the retention settings and
  `web.refresh_seconds`.
- Threads: HTTP event loop, 2 OIDC workers, check workers, scheduler, alert
  delivery, history writer, up to two cleanup threads. `MonitorEngine`
  shutdown stops the web server, scheduler and workers before the stores are
  destroyed.
- File handles are RAII: `SqliteDb` closes in its destructor, curl handles are
  owned by small wrappers, and `MonitorEngine` owns every long-lived object.
- Docker adds a `HEALTHCHECK` (`pinghq --healthcheck`) with a 5 s timeout and 3
  retries; the orchestrator restarts an unhealthy container.
