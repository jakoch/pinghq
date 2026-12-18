# Features: pinghq

## Project Goals

- Minimal memory and CPU usage
- Service monitoring (HTTP, TCP, ICMP)
- Configurable check intervals
- Incident response and alerting
- Lightweight web interface (Mongoose)
- OIDC admin login
- Priority-queue-based scheduler
- Rolling incident history

## Service Monitoring

- HTTP, TCP, ICMP (native ping) and custom-command checks
- Per-service interval, timeout, failure threshold, tags and maintenance flag
- Scheduler feeding a parallel task queue; configurable worker pool
- Low-power friendly; no microcontroller target (POSIX sockets/threads, SQLite)

## Data Handling

- In-memory live state; SQLite for persistence
- Rolling incident history (`incident_retention_days` age purge + `max_closed_incidents` cap, oldest first, cascade of `incident_events`; open incidents never purged)
- Persistent check history in `check_history.db`: asynchronous batched writer (WAL, bounded buffer, backpressure), retention by days and per-service count
- Analytics over incidents and check history: uptime, failures, average latency, downtime, MTTR, longest incident
- On-demand JSON/HTML status reports written to disk

## Embedded Webserver (Mongoose)

- Runs in the same process as the monitoring engine
- Public status page (HTML), status JSON and Prometheus metrics
- Versioned REST API `/api/v1`: status, incidents (list/get/create/patch), history JSON/CSV, analytics, SSE events
- Admin UI: configuration for services, alerts, web, flap, history and incidents; users; OIDC/GitHub identity allowlist; check-history sparklines; analytics; active sessions
- Server-sent events pushing status, incident and config updates
- Static assets served only from the configured `static_dir`

## Operational Modes

- Static (non-interactive): current state only, no web server, incidents/notifications/REST/admin panel off; all changes via config files
- Interactive (admin): full web UI, REST API, notifications, incidents and real-time SSE updates

## Authentication & Sessions

- Multi-user administration with `viewer` / `operator` / `admin` roles; last admin protected
- Local password login (Argon2id), forced first password change, password policy with common-password screening
- OIDC login (authorization code + PKCE, RS256 ID-token validation, issuer+subject allowlist linked to a user; no auto-provisioning)
- Session cookies `HttpOnly; SameSite=Strict`, 30-minute absolute lifetime; `Secure` + `__Host-` prefix in HTTPS mode
- CSRF protection on every mutation
- Rate limits: login, incident creation, re-verification, and 600 requests/minute per address on the v1 API
- Step-up re-verification (5 minutes) before closing incidents, revoking sessions or changing config/users/identities
- Active-session listing and revocation per user
- Security event log to stderr (login, CSRF, rate limit, reverify, account changes)

## Notifications

- Webhook (Slack-compatible JSON) and e-mail (SMTP) alerts on down/recovery/maintenance and flap start/stop
- Delivery timeout, bounded retries and a bounded queue

## Security Hardening

- Content-Security-Policy with a per-response nonce (no inline handlers or style attributes), nosniff, Referrer-Policy, Cross-Origin-Resource-Policy; HSTS at the reverse proxy
- Form body caps, bounded history queries, generic error pages with details only in the operator log
- Non-root container user, owner-only data files, atomic config writes

## Monitoring Engine

- **Service definition:** id, name, type (HTTP/TCP/ICMP/custom), target, interval, timeout, failure threshold, tags, maintenance
- **Health checks:** HTTP request with status code and latency; TCP connect; ICMP RTT; custom command (runs through the shell by design)
- **Aggregation:** up/down/unknown plus a separate `is_flapping` modifier (transitions within a window start it, quiet time stops it), `degraded` aggregate, `pinghq_service_flapping` metric, one flap alert per episode, flap events on the incident timeline
- **Alerting:** notification on status changes, retries, and check history written to SQLite
- **Integration:** results feed the dashboard, the REST API and SSE

## Deployment

- Standalone binary or multi-stage Docker image (non-root, healthcheck)
- Caddy reverse proxy terminates TLS; docker compose setup under `deploy/`

## Quality & Security Automation

- Catch2 unit/integration suite, ASan/UBSan/TSan presets, libFuzzer targets, Catch2 benchmarks
- Coverage report with floors and a ratchet
- Authenticated OWASP ZAP scan of the admin UI and API
- clang-tidy (CERT family), cppcheck, cpplint, clang-format gates
- CycloneDX SBOM, Dependabot, Trivy image scan
- ASVS 5.0 assessment: `docs/asvs-security.md`, summary in `docs/implemented-standards.md`
