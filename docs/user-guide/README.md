# pinghq User Guide

## Overview

pinghq is a lightweight monitoring engine for self-hosted environments, optimized for low-power hardware.

There are two ways to use it:

- **Static mode:** monitors your services and updates two reports: a status dashboard (HTML) and a `status.json` file.
- **Interactive mode:** adds a built-in webserver (Mongoose), a status REST API, and admin-only incident management.

## Getting Started

1. Install dependencies and build the project
2. Configure services to monitor (HTTP, TCP, ICMP)
3. Start the engine and access the web interface

## Web Interface

The web surface shows live service status publicly and adds an admin-only area for login, password change, and incident management. Services are still configured through the JSON config file; admin login via OAuth (GitHub/Google) is planned for a later slice.

### Enabling the server

The server is disabled by default. In static mode no port is bound, and the engine still writes `status.json` and `status.html` (relative paths resolve against `data_dir`, so by default they land in `./data`). Add this to `config.json` to enable the server:

```json
"web": {
  "enabled": true,
  "bind": "127.0.0.1",
  "port": 8080,
  "static_dir": "",
  "refresh_seconds": 0
}
```

- It binds loopback (`127.0.0.1`) by default; change `bind` deliberately if remote access is needed. `port: 0` requests an OS-assigned port.
- Available public routes (`POST` is accepted globally, but on these GET-only paths it returns `404`; other methods return `405 Allow: GET, POST`):
  - `/`, `/status`, `/status.html` — live HTML status page
  - `/status.json`, `/api/status` — status JSON, same shape as the report file. Each service includes `is_flapping`, `flap_started_at` (timestamp or `null`), and `flap_transition_count` in addition to `status` (`status` itself stays `up`/`down`/`unknown`; flapping is a modifier). A service that is flapping but not down makes aggregate `status` `degraded`.
  - `/metrics` — plain-text metrics, including `pinghq_service_flapping{id="..."}` (`1` while flapping, else `0`)
  - `/assets/<name>` — optional static files from `static_dir` (missing/disallowed paths → `404`)
- Admin/incident routes: `GET /login`, `POST /login`, `POST /logout`, `GET`/`POST /admin/password`, `GET /incident/list`, `POST /incident/create`, `POST /incident/close?id=N`. All except `POST /login` require a session cookie; every POST requires a CSRF token (`POST /login` uses the separate nonce cookie and hidden field). Details are below.
- Public status requests never change state: reports are still written by the engine only. Set `refresh_seconds` greater than `0` for browser auto-refresh.
- WebSockets/server push are not part of this slice. Admin login and incident management are described below.

### Browser security expectations

The web server speaks plain HTTP; TLS belongs to a reverse proxy (the shipped
`deploy/Caddyfile` terminates HTTPS and sets HSTS). Every response carries
`X-Content-Type-Options: nosniff`, `Referrer-Policy: no-referrer` and
`Cross-Origin-Resource-Policy: same-origin`; HTML documents additionally get a
nonce-based `Content-Security-Policy` that allows only the page's own inline
style/script elements. Browsers without CSP support still get escaped HTML -
the policy is defense in depth, not a functional requirement. Enable
`web.secure_cookies` only when the browser reaches the app over HTTPS:
otherwise the `Secure`/`__Host-` session cookie is never sent back and login
cannot work. pinghq itself sends no HSTS header.

## Admin login and incidents

### Login flow

1. On first start with the web server enabled, pinghq generates a random bootstrap password for the single user `admin`, writes it to `<data_dir>/initial_admin_password` with owner-only permissions, and logs only the file path. `data_dir` defaults to `./data` and holds `pinghq.db` plus this file.
2. `GET /login` serves a login form with a hidden `csrf` field and a `pinghq_login_nonce` cookie. Submit `username=admin`, `password` and that `csrf` value as `application/x-www-form-urlencoded` to `POST /login`. A successful login returns `303` to `/admin/password` while a password change is required, otherwise to `/`, and sets a `pinghq_session` cookie (`HttpOnly; SameSite=Strict; Path=/; Max-Age=1800`; `Secure` and the `__Host-` prefix when `web.secure_cookies` is true). Failures return `401`, and five failed logins from one IP within 60 seconds trigger rate limiting.
3. A forced password change is required on first login: `GET/POST /admin/password` takes `current_password` and `new_password` (plus the CSRF token). Incident endpoints return `403` until the change is done. Changing the password deletes all sessions, clears the cookie, redirects to `/login`, and removes the bootstrap file. New passwords must be at least 15 characters, must not contain `pinghq` or `admin` (case-insensitively), and are screened against a ranked common-password list (the policy-length entries of the SecLists top-100k list plus curated long forms such as `password1234567`, `12345678901234567890` and `PASSWoRDassword`).
4. Sessions expire 30 minutes after issue (absolute, never extended by activity; there is no idle timeout). The short limit is intentional for a single-operator admin area on a low-power device. Details: `docs/session-management.md`. `POST /logout` deletes the server-side session and clears the cookie. The public status routes (`/`, `/status.json`, `/api/status`, `/metrics`) remain available without a session.

### Step-up verification

Sensitive operations - closing an incident, revoking a session (including "sign out all other sessions" on `/admin/password`) and mutations under `/admin/config`, `/admin/users` and `/admin/identities` - require a recent password re-entry. An unverified session gets `403` with the form at `/admin/reverify` (the JSON API returns `403 step_up_required`); `POST /admin/reverify` with the current password verifies the session for five minutes. The state is per session and is dropped on logout, password or role changes and user deletion, so a stolen cookie that has not re-verified cannot use those operations. An OIDC user who does not know a local password must have an admin reset it.

### Multi-factor authentication (TOTP)

MFA is opt-in per user and uses RFC 6238 TOTP (30-second step, 6 digits, HMAC-SHA1), so any standard authenticator app works. It is deliberately not mandatory: the break-glass local `admin` must still be able to log in with a password alone when the second factor is unavailable, and an administrator can reset another user's MFA (ASVS `V6.3.3` rationale). OIDC logins rely on the identity provider's own second factor; the IdP's `amr`/`acr` claims are not consumed (`V6.8.4` stays open).

- **Enrolment (`/admin/mfa`, any role):** the page shows the current status and, while MFA is disabled, a fresh base32 secret plus an `otpauth://totp/...` URI. Submit `secret`, a current `code` and the CSRF token to `POST /admin/mfa/enable`. Enabling shows ten one-time recovery codes exactly once; only their SHA-256 hashes are stored. `POST /admin/mfa/recovery` regenerates them (shown once), and `POST /admin/mfa/disable` requires the current password and a valid code.
- **Login with MFA:** after a correct password, `POST /login` returns `303` to `/login/mfa` and sets the `pinghq_mfa_pending` cookie (`HttpOnly; SameSite=Strict; Path=/; Max-Age=300`) instead of a session. The challenge is server-side, single-use, bound to that cookie, expires after five minutes, and at most 64 are pending. `GET /login/mfa` renders the code form; `POST /login/mfa` accepts a TOTP code or a recovery code (each recovery code works once) and then issues the normal session. The hidden `challenge` field must match the cookie. Wrong codes return `401`, a missing/mismatched challenge `403`, and a consumed or expired challenge `400`. Code attempts share the login rate-limit bucket (5 per 60 seconds per IP), replayed TOTP steps are rejected, and codes are compared in constant time.
- **Admin reset:** `/admin/users` has a `Reset MFA` button per user (`POST /admin/users/mfa-reset`, admin only) for a lost device. Enable, disable, reset, and failed MFA logins are written to the security log without secrets or codes.

### CSRF-protected forms

The authenticated dashboard embeds the session CSRF token as a hidden `csrf` field in every incident create and close form, and in the sign-out form. It also links to `/admin/password` so the change form is discoverable after login. All state-changing POSTs (`/login`, `/login/mfa`, `/admin/password`, `/admin/mfa/*`, `/logout`, `/incident/create`, `/incident/close?id=N`) require a valid token; login and the MFA challenge use a separate double-submit cookie and hidden field. Tokens are compared in constant time and a missing or wrong token is rejected with `403`.

### Input validation

- **Trusted config JSON:** the config file is operator-controlled local input. Fields must match the documented types; intervals, timeouts and failure thresholds must be positive integers; `web.port` must be in `0..65535`; `web.bind` must be a non-empty address; `data_dir` must not be empty. `web.allowed_origin` is optional and defaults to `""` (no CORS header). When set, it must be a fixed `http://host[:port]` or `https://host[:port]` value — no path, whitespace, CR/LF, comma or `*`, and an optional port in `0..65535`. Invalid values fail config loading with an `allowed_origin` field error, and the configured value (never an arbitrary request `Origin` or `*`) is the one returned in `Access-Control-Allow-Origin`.
- **Proxy headers:** `X-Forwarded-Host`/`X-Forwarded-Proto` (used for the OIDC redirect URI) and `X-Forwarded-For` (rate limiting and per-IP SSE limits) are honored only when the TCP peer is inside `auth.trusted_proxies` (IPv4 CIDRs). For `X-Forwarded-For` the rightmost address that is not itself a trusted proxy is used; malformed entries fall back to the peer address. `Forwarded` and `X-Real-IP` are never trusted.
- **Static paths:** `/assets/<name>` values are URL-decoded once, then rejected if they contain `..`, a leading `/`, a backslash, a drive letter or control characters. Only allowlisted extensions are served, and the resolved path must be a regular file canonically contained under `static_dir` (symlinks leaving the directory are rejected). VCS metadata and dotfiles are denied too: any relative path component equal to `.git`, `.svn` or `.hg`, or starting with `.` (for example `sub/.git/config`), is not served and returns `404`.
- **Incident inputs (implemented):** `?id=` on `/incident/close` is validated on every request — it must be a positive integer; invalid values return `400`, and unknown or already-closed ids return `404`. `service_id` must match a configured service (otherwise `400`), `status` must be `down` or `maintenance`, and `description` is trimmed and then capped at 2000 UTF-8 bytes. Form bodies must be `application/x-www-form-urlencoded` and at most 8 KiB. Descriptions are stored with bound SQL parameters and rendered escaped in HTML and JSON.

After logging in, use the per-service form on the dashboard to open a `down` or `maintenance` incident (at most one open incident per service), and the close form on an open row to close it and restore the previous status. `GET /incident/list` lists open and closed incidents as JSON for admins only. Automatic downtime/degradation detection remains the engine's job; webhook and e-mail alerts on status transitions are described in [Alerts](#alerts). `GET /incident/list` incidents include an `events` array; `flap_start`/`flap_stop` entries are appended to an already-open incident (never auto-created).

**Per-service maintenance.** Set `"maintenance": true` on a service to ship it in maintenance (default `false`). Effective maintenance = config flag OR active maintenance incident; Maintenance suppresses normal up/down alerts; `on_maintenance` gates enter/leave; not suppressed by flap; closing a maintenance incident leaves a config-`true` service still in maintenance; `degraded` aggregate; no global flag; no runtime reload.

```json
{ "id": "web", "name": "Web", "type": "http", "target": "http://127.0.0.1", "maintenance": true }
```

**Persistent check history.** Every check persisted to `check_results` in separate `check_history.db`; bounded `check_history_retention_days`/`max_check_results` (per service, `0` disables)/`cleanup_interval_seconds`; no query API; separate from incidents; no render change. Writes are asynchronous (batched WAL writer, `synchronous=NORMAL`): a crash can lose buffered rows and a power loss can lose recent commits, graceful shutdown drains, and audit-grade deployments can use `synchronous=FULL`.

```json
"history": {
  "check_history_retention_days": 90,
  "max_check_results": 100000,
  "cleanup_interval_seconds": 3600
}
```

Age purge on `checked_at` (UTC), then the per-service cap (oldest first); `0` disables each.

**Rolling incident history.** Closed incidents are retained and rolled out automatically; **open incidents are never purged**. Retention uses UTC `closed_at`: first delete closed incidents older than `incident_retention_days` (default 90; `0` disables), then cap closed incidents at `max_closed_incidents` (default 1000; `0` disables; oldest first); `incident_events` are removed with their incident. Cleanup runs on startup, periodically (`cleanup_interval_seconds`, default 3600), and after an incident closes. Top-level `incidents` config. Persistent check-result history is separate. Closed history remains in `GET /incident/list`.

```json
"incidents": {
  "incident_retention_days": 90,
  "max_closed_incidents": 1000,
  "cleanup_interval_seconds": 3600
}
```

## Flapping

A service with rapid `up <-> down` changes is flagged **flapping** (a modifier on `status`, configured under top-level `flap`: `enabled`, `window_seconds`, `start_threshold`, `stability_seconds`). The dashboard shows an amber **flapping** badge with the transition count and start time; JSON/metrics expose `is_flapping`, `flap_started_at`, `flap_transition_count`, and `pinghq_service_flapping`. While flapping, transition alerts are suppressed in favor of one `flap_start` and one `flap_stop` (maintenance alerts are not suppressed); `kind`, `transition_count`, `window_seconds`, `episode_seconds` are added to alert payloads. Flap state resets on restart.

```json
"flap": {
  "enabled": true,
  "window_seconds": 900,
  "start_threshold": 3,
  "stability_seconds": 600
}
```

## Alerts

Alerts notify on service status transitions (`up → down`, `down → up`, and maintenance on/off) via webhook, SMTP e-mail, or both. They are **off by default**: no delivery process is started until you enable them. Add this to `config.json`:

```json
"alerts": {
  "enabled": true,
  "webhook_url": "https://hooks.slack.com/services/T000/B000/XXXXXXXX",
  "email": {
    "enabled": false,
    "starttls": false,
    "smtp_url": "smtp://127.0.0.1:25",
    "from": "pinghq@example.com",
    "to": "ops@example.com",
    "username": "",
    "password": ""
  },
  "on_down": true,
  "on_recovery": true,
  "on_maintenance": false,
  "timeout_seconds": 10,
  "max_retries": 2
}
```

- `alerts.enabled = true` requires at least one active channel: a non-empty `webhook_url` **or** `alerts.email.enabled = true`. In **e-mail-only** mode `webhook_url` is empty and the webhook is skipped. Setting `alerts.email.enabled = true` while `alerts.enabled = false` is a config error (`alerts.email.enabled`).
- `webhook_url` (default empty) must be empty while `alerts.enabled = false` and match `http(s)://host[:port][/path]` when used - no whitespace, quotes or `*`; `&`, `?` and `=` are allowed; an optional port must be in `0..65535`. Invalid values fail config loading with an `alerts.webhook_url` error.
- E-mail (`alerts.email`) is **off by default**. Fields: `enabled` (default `false`), `starttls` (default `false`), `smtp_url`, `from`, `to`, `username`, `password` (all default to empty strings; the values above are examples). When enabled, `smtp_url`, `from` and `to` are required: `smtp_url` must be `smtp://host[:port]` or `smtps://host[:port]` with a port in `0..65535`, and `from`/`to` must be plain e-mail addresses (no CR/LF or spaces). `username` and `password` must be either both empty (no authentication) or both set, and may not contain CR/LF, quotes, or backslashes; invalid values fail config loading with a field-named `alerts.email.*` error. While `email.enabled` is `false`, the other e-mail fields are ignored (only their types are checked).
- `smtps://` uses implicit TLS and never needs STARTTLS; with `smtp://`, set `starttls: true` to require STARTTLS. Plain `smtp://127.0.0.1:25` with `starttls: false` remains valid for a local relay.
- Event kinds: `on_down` (default `true`) alerts on a transition to `down`, `on_recovery` (default `true`) alerts on a return to `up`, and `on_maintenance` (default `false`) alerts when a maintenance incident opens or closes. **Maintenance alerts require `on_maintenance: true`** — they are not sent by the other switches.
- Alert delivery happens in-process through libcurl: the webhook is an HTTP(S) POST with `Content-Type: application/json` and the JSON payload, and e-mail is uploaded to the configured `smtp://`/`smtps://` server as an RFC-822 message. libcurl handles TLS, so HTTPS endpoints and Slack incoming webhooks work even though HTTP checks only support plaintext `http://` targets; when `SSL_CERT_FILE` is set, its path is used as the CA bundle. SMTP credentials are passed to libcurl from the in-memory configuration, and no payload, mail, or curlrc files are written. Alerts do not require the web server to be enabled.
- Both channels can be active at once: each transition is delivered via webhook and e-mail sequentially, the attempt succeeds only if every enabled channel succeeds, and a failure in either channel triggers the shared retry.
- `timeout_seconds` (default `10`, range `1..300`) bounds each delivery attempt; `max_retries` (default `2`, range `0..5`) sets retries after a failed delivery. Delivery failures are logged to stderr and never stop monitoring. On shutdown, `stop()` can wait up to `timeout_seconds` for one delivery in flight, or up to `2 × timeout_seconds` when both channels are active (two sequential channel deliveries per attempt); retry waits themselves are interruptible.

## Deployment

### Docker deployment (reverse-proxy TLS)

`deploy/` contains a container setup in which Caddy terminates HTTPS with an automatically renewed Let's Encrypt certificate and forwards plain HTTP to pinghq over an internal network. Only Caddy publishes ports; the pinghq container has no published port.

1. `cd deploy && cp .env.example .env` and set `PINGHQ_DOMAIN` to a hostname that resolves to this machine. Ports 80/443 must be reachable from the internet for the HTTP-01 challenge (use a DNS-01 setup when they are not).
2. Provide `/data/config.json` with at least:
   ```json
   "data_dir": "/data",
   "status_json_path": "/data/status.json",
   "status_html_path": "/data/status.html",
   "web":  { "enabled": true, "bind": "0.0.0.0", "port": 8080, "secure_cookies": true },
   "auth": { "external_base_url": "https://status.example.com",
             "trusted_proxies": ["172.28.0.0/16"] }
   ```
   `172.28.0.0/16` is the compose network. Relative `status_json_path`/`status_html_path` values are resolved against `data_dir`, so with the default `data_dir` they land in `./data`. Inside the container only `/data` is writable, so set them explicitly to `/data/...` (as above): the root filesystem is read-only and the process runs as UID 10001.
   Seed the volume once with
   `docker compose create pinghq && docker compose cp ../config.json pinghq:/data/config.json`, then `docker compose up -d --build`.
3. Open `https://<PINGHQ_DOMAIN>/` and log in with the bootstrap password from the `pinghq-data` volume (`initial_admin_password`).

Prebuilt images are published on every push to `main` and on `v*` tags as `ghcr.io/<owner>/pinghq`, and on Docker Hub as `docker.io/<DOCKERHUB_USERNAME>/pinghq` when the `DOCKERHUB_USERNAME`/`DOCKERHUB_TOKEN` repository secrets are set (GHCR uses the workflow token). Published images are `linux/amd64` only. The `Container Image` workflow smoke-tests the image before publishing: it starts the container, waits for the Docker healthcheck, runs `pinghq --healthcheck` and verifies that an ICMP check reports the service `up`.

Notes:

- Caddy sets `Strict-Transport-Security` (HSTS). pinghq itself remains HTTP-only, so it must never be reachable directly from outside the internal network.
- `auth.trusted_proxies` is the only source of truth for proxy headers: `X-Forwarded-Host`/`X-Forwarded-Proto` (OIDC redirect URI) and `X-Forwarded-For` (rate limiting and per-IP SSE limits) are ignored from any other peer. Only the rightmost untrusted `X-Forwarded-For` entry is used.
- The runtime image ships no `curl` or `ping`: alerts are delivered in-process through libcurl, the container healthcheck is answered by the binary itself (`pinghq --healthcheck`), and ICMP checks use Linux ping sockets (the compose file widens `net.ipv4.ping_group_range`; environments that grant `CAP_NET_RAW` to the process use the raw-socket fallback). CUSTOM checks run through `/bin/sh`, so their external commands must be present in the image.
- The container runs as UID 10001 with a read-only root filesystem; `/data` is the only writable volume, and `docker compose` keeps `pinghq`, `caddy` and their data on private volumes.
- Docker provides process isolation, not a replacement for authentication: keep the session/CSRF protections and the TLS termination in place.

## Advanced Configuration

- Set custom check intervals
- Enable/disable rolling incident history
- Customize status page appearance

## Limitations

- HTTP checks support plaintext `http://` targets only; HTTPS/TLS is not supported in this slice.
- CUSTOM checks expect short-lived shell commands; the configured `timeout` is not enforced.

## Support

For more details, see [features.md](../../features.md).
