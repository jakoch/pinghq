# REST API v1

The machine-readable OpenAPI description of this surface is
[`openapi.yaml`](openapi.yaml); this document remains the prose reference.

`pinghq` exposes a versioned, JSON-only REST API under `/api/v1` for the
existing status and incident functionality. It is a thin alias layer: the
legacy web UI routes (`/login`, `/admin/*`, `/incident/*`, `/api/status`,
`/status.json`, `/metrics`, static assets) are unchanged. This document covers
only v1.

This covers the versioned REST surface only; the interactive admin panel is
described in [`user-guide/README.md`](user-guide/README.md).

## Base and content type

- Base path: `/api/v1`
- All v1 responses are `application/json; charset=utf-8`.
- Existing security headers (`X-Content-Type-Options: nosniff`, CORS policy)
  still apply; no permissive CORS was added.
- The API only exists in interactive mode. In static mode no HTTP server is
  started, exactly as before.
- No `/api/v1/admin/password` route exists; password changes stay on the
  legacy `/admin/password` form.

## Endpoints

| Method | Endpoint | Auth | Purpose |
| ------ | -------- | ---- | ------- |
| GET | `/api/v1/status` | anonymous allowed | Overall status + services (alias of `/api/status`) |
| GET | `/api/v1/incidents` | admin session | List incidents, optionally filtered |
| GET | `/api/v1/incidents/{id}` | admin session | Retrieve one incident |
| POST | `/api/v1/incidents` | admin session + CSRF | Create an incident |
| PATCH | `/api/v1/incidents/{id}` | admin session + CSRF | Update description and/or close |

Any other method on a v1 route returns `405` with a route-specific `Allow`
header:

- `/api/v1/status` → `Allow: GET`
- `/api/v1/incidents` → `Allow: GET, POST`
- `/api/v1/incidents/{id}` → `Allow: GET, PATCH`

Legacy non-v1 routes keep `Allow: GET, POST`. `OPTIONS` is not implemented.
Unknown v1 paths return a JSON `404`.

## Authentication and CSRF

- Sessions use the existing cookie (`pinghq_session` / `__Host-pinghq_session`),
  validated by `AuthManager`. There are no bearer tokens or API keys.
- `GET /api/v1/status` follows the same read-only rule as `/api/status`:
  anonymous callers are allowed.
- `GET /api/v1/incidents*` and `GET /api/v1/history*` require a valid session (any
  role: `viewer`, `operator` or `admin`).
- Incident mutations require the `operator` or `admin` role.
- `POST`/`PATCH` require an admin session **and** a CSRF token.
- CSRF transport: the `X-CSRF-Token` request header **or** a top-level `csrf`
  JSON string field. The value is compared to the session CSRF token in
  constant time. If both are present and disagree, the request is rejected with
  `403 invalid_csrf`. A missing or empty token is also `403`.
- A `must_change_password` admin session is rejected with `403
  password_change_required` on v1 reads (`GET /api/v1/status`,
  `GET /api/v1/incidents*`) as well as on mutations. Anonymous
  `GET /api/v1/status` remains allowed.

Ordering for v1 mutations is: authentication (`401`) → `must_change_password`
(`403`) → item-id validation (`404`, item route) → body size (`413`) →
content type (`415`) → JSON parse (`400`) → CSRF (`403`) → field/semantic
validation (`422`).

## OIDC login (admin access)

OIDC is an **additional** login method; local `POST /login` remains available as
a break-glass path. The flow is the authorization-code flow with PKCE (S256).
A successful login issues the same session cookie as local login.

Configuration (`auth` section of `config.json`):

```json
{
  "auth": {
    "oidc_providers": [
      {
        "name": "google",
        "issuer": "https://accounts.google.com",
        "client_id": "...",
        "client_secret": "...",
        "scopes": ["openid", "email", "profile"],
        "button_text": "Login with Google",
        "button_color": "#4285F4"
      }
    ],
    "external_base_url": "https://status.example.com",
    "trusted_proxies": ["10.0.0.0/8"]
  }
}
```

`issuer`, `client_id` and `client_secret` are required; `scopes` defaults to
`openid email profile`. The issuer must be an `https://` URL (plain `http://`
is accepted only for loopback hosts, for local development). `external_base_url`
must be an HTTPS URL and is used to build the redirect URI when the server runs
behind a reverse proxy. `trusted_proxies` accepts IPv4 CIDR strings:
`X-Forwarded-Host` / `X-Forwarded-Proto` are honored for redirect-URI
construction only when the peer address falls inside one of those ranges;
otherwise the headers are ignored and the request's `Host` header is used.

Endpoints:

- `GET /login` — renders a button per configured provider.
- `GET /login/oidc?provider=<name>` — creates a single-use state, nonce and
  PKCE verifier (10-minute lifetime), then redirects (`303`) to the provider's
  `authorization_endpoint`. The state is stored server-side, never in a cookie.
- `GET /login/oauth_redirect?code=<code>&state=<state>` — callback. It consumes
  the state, exchanges the code at the `token_endpoint`, verifies the RS256 ID
  token signature against the provider's JWKS and validates `iss`, `aud`,
  `exp`, `iat` and `nonce` (60 s clock skew). The identity key is
  `oidc|<issuer>|<sub>` and must be present in the `admin_identities` allowlist;
  there is no automatic provisioning. On success it sets the session cookie and
  redirects (`303`) to `/`.

Callback errors: `400` for missing/unknown/replayed state or failed token
exchange, `401` for ID token validation failure, `403` for an identity outside
the allowlist, `502` when the provider is unreachable. The local admin identity
`local|admin` is seeded on startup and cannot be removed (break-glass). External
identities are managed at `/admin/identities` (admin role, session + CSRF
protected): `GET` lists them, `POST /admin/identities` adds one (`identity_key`,
`type` = `oidc` or `github`, `user_id`), and `POST /admin/identities/delete`
(`id`) removes one.

## Roles

Users live in the `users` table and have one role: `viewer` (read the admin
area, SSE, own password), `operator` (viewer + incident mutations) or `admin`
(operator + configuration, users and identities). Admins manage users at
`/admin/users` (add, change role, reset password, delete); the last admin cannot
be deleted or demoted. OIDC identities map to a user, so they inherit that
user's role.

Authorization is function-level only: there are no per-field read or write
permissions - a role that may read a resource sees all of its fields (API
responses never contain secrets; config forms mask them). No environmental or
contextual attribute (time of day, IP address, location, device) is used in an
authentication or authorization decision; `auth.trusted_proxies` only affects
how redirect URIs are derived from forwarded headers. Adaptive controls and
device posture checks are not implemented.

Sensitive operations require a recent re-verification ("step-up"): closing an
incident, revoking a session, and every mutation under `/admin/config`,
`/admin/users` and `/admin/identities`. `POST /admin/reverify` with the current password verifies
the session for 5 minutes; the form lives at `/admin/reverify`, and the JSON
API answers `403 step_up_required`. Verification is per session and is cleared
by logout, password or role changes and user deletion. An OIDC user who does
not know a local password must have an admin reset it.

## Analytics

`GET /api/v1/analytics?from=&to=` (any role) returns incident and check-history
KPIs for an inclusive window, defaulting to the last 7 days. `from`/`to` are
`YYYY-MM-DDTHH:MM:SSZ`; invalid values or `from > to` return `400
invalid_window`. Downtime is clipped to the window, MTTR uses incidents closed
inside it (open incidents count only in `incidents_open`), and uptime is
successful checks divided by total checks. Without a check-history database the
check fields are `null`; the incident fields are always present.

```json
{
  "from": "2026-12-02T00:00:00Z",
  "to": "2026-12-09T00:00:00Z",
  "overall": {"incidents_open": 0, "incidents_closed": 2, "downtime_seconds": 120,
              "mttr_seconds": 60, "longest_incident_seconds": 90,
              "checks": 500, "failures": 5, "uptime_percent": 99.00,
              "avg_latency_ms": 4.20},
  "services": [{"service_id": "web", "name": "Web", "...": "same fields"}]
}
```

`/admin/analytics` renders the same report as tables.

## Status object

`GET /api/v1/status` returns the exact schema of the existing
`StatusRenderer::render_json`:

```json
{
  "generated_at": "2026-12-04T12:00:00Z",
  "status": "up",
  "services": [
    {
      "id": "web",
      "name": "Web",
      "type": "http",
      "status": "up",
      "last_checked": "2026-12-04T12:00:00Z",
      "is_flapping": false,
      "flap_started_at": null,
      "flap_transition_count": 0,
      "latency_ms": 12.5,
      "error_message": "",
      "tags": ["prod"]
    }
  ]
}
```

`status` is the aggregate service status. `last_checked` and
`flap_started_at` are timestamps or `null`.

## Incident object

Both list and single-incident endpoints use the same object shape:

```json
{
  "id": 1,
  "service_id": "web",
  "status": "down",
  "description": "HTTP 500 from upstream",
  "opened_at": "2026-12-04T12:00:00Z",
  "closed_at": null,
  "events": [
    {
      "id": 1,
      "kind": "flap_start",
      "message": "Flapping started",
      "created_at": "2026-12-04T12:00:00Z"
    }
  ]
}
```

`status` is the incident kind (`down` or `maintenance`). Closure is represented
by `closed_at`, not a status value. `closed_at` is a timestamp or `null`.
Incident events only carry `flap_start` / `flap_stop`; closing does not append
an event.

## Error object

Every v1 error returns the same JSON envelope:

```json
{
  "error": {
    "code": "invalid_status",
    "message": "status must be down|maintenance",
    "status": 422
  }
}
```

`code` is a stable snake_case identifier, `message` is safe for clients (no
SQLite or internal details), and `status` mirrors the HTTP status. Legacy
routes keep their plain-text error bodies.

Stable codes used by v1 include: `unauthorized`, `password_change_required`,
`invalid_csrf`, `unsupported_media_type`, `invalid_json`, `payload_too_large`,
`invalid_body`, `unknown_field`, `invalid_service_id`, `unknown_service`,
`invalid_status`, `invalid_description`, `invalid_incident`,
`incident_already_open`, `invalid_query`, `unknown_query_param`, `not_found`,
`method_not_allowed`, `rate_limited`, `internal_server_error`.

## Status codes

| Code | Meaning |
| ---- | ------- |
| 200 | Success |
| 201 | Incident created; carries `Location: /api/v1/incidents/{id}` |
| 400 | Malformed request: invalid/empty JSON, malformed query, unknown or invalid query parameter |
| 401 | Missing or invalid admin session |
| 403 | Invalid/missing/disagreeing CSRF, or `must_change_password` session |
| 404 | Unknown v1 path, unknown incident id, or non-integer/non-positive id |
| 405 | Method not allowed (route-specific `Allow`) |
| 409 | Duplicate open incident for the service |
| 413 | Request body too large |
| 415 | Unsupported `Content-Type` (must be `application/json`) |
| 422 | Invalid field, unknown field, wrong type, unknown service, or unsupported transition |
| 429 | More than 600 v1 requests per minute from one client address; carries `Retry-After: 60` |
| 500 | Internal server error |

## List incidents

`GET /api/v1/incidents` accepts only these query parameters:

| Parameter | Values | Default | Meaning |
| --------- | ------ | ------- | ------- |
| `status` | `open`, `closed`, `all` | `all` | Filter by open (`closed_at` null) or closed incidents |
| `service_id` | exact service id | none | Restrict to one service |

Results are ordered by `id DESC` (newest first). Unknown query parameters,
malformed query encoding, or an invalid `status` value return `400`.

Examples:

```
GET /api/v1/incidents
GET /api/v1/incidents?status=open
GET /api/v1/incidents?status=closed&service_id=web
```

## Get one incident

`GET /api/v1/incidents/{id}` returns the incident object. `{id}` is a single
path segment containing a positive decimal integer. Non-integer or
non-positive ids, unknown ids, extra path segments, and a trailing slash return
`404`. Query parameters are not defined on this route; any query returns `400`.

## Create incident

`POST /api/v1/incidents` with `Content-Type: application/json`:

```json
{
  "service_id": "web",
  "status": "down",
  "description": "HTTP 500 from upstream",
  "csrf": "..."
}
```

- `service_id` is required, must be a non-empty string, and must match a
  configured service. Unknown services return `422 unknown_service`.
- `status` is required and must be `down` or `maintenance`. `closed` and any
  other value return `422 invalid_status`.
- `description` is optional. It is a string, trimmed, and at most 2000
  characters; violations return `422 invalid_description`.
- An unknown field or a wrong JSON type returns `422`.
- Only one open incident per service is allowed; a duplicate returns
  `409 incident_already_open`.
- On success the response is `201 Created` with the created incident body
  (read back after insert) and a `Location: /api/v1/incidents/{id}` header.

The CSRF token may alternatively be sent as `X-CSRF-Token` instead of the
`csrf` field.

## Update incident

`PATCH /api/v1/incidents/{id}` with `Content-Type: application/json`. All
fields are optional; omitted fields keep their current values. An empty object
`{}` is a successful no-op (`200`).

```json
{
  "description": "Updated summary",
  "status": "closed",
  "csrf": "..."
}
```

- `description`: string, trimmed, at most 2000 characters, else `422`. It
  updates the stored description independently of closing and works on both
  open and already-closed incidents.
- `status`: the only accepted value is `"closed"`. It closes the incident using
  the same path as the legacy close route, restoring service state and running
  retention cleanup. `"down"`, `"maintenance"`, and every other value return
  `422 invalid_status`; there is no severity change and no reopening in v1.
- Repeated close of an already-closed incident is **idempotent**: it returns
  `200` with the incident, writes no duplicate events, and is not an error.
- When `description` and `status: "closed"` are combined, the description is
  applied first and then the incident is closed.
- Unknown fields and wrong types return `422`. Unknown or non-positive ids
  return `404`. Query parameters are not defined on this route; any query
  returns `400`.
- On success the response is `200` with the updated incident object. The
  incident id/status and creation-time fields are not otherwise mutable.

## Body and content-type rules

- `POST` and `PATCH` require `Content-Type: application/json`; parameters such
  as `; charset=utf-8` are allowed. Any other content type returns `415`.
- Empty or whitespace-only bodies and malformed JSON return `400 invalid_json`.
- A JSON value that is not an object returns `422 invalid_body`.
- Unknown JSON fields and wrong JSON types return `422`.
- Bodies larger than the existing form limit return `413 payload_too_large`.

## Legacy compatibility

v1 is purely additive. The following remain byte-for-byte compatible with their
previous behavior, including bodies, status codes, headers, form encoding, and
the form-field `csrf` token:

- `/login`, `/logout`, `/admin/password`, `/admin/*`, `/incident/*`
- `/api/status`, `/status.json`, `/metrics`, `/status`, `/assets/*`
- Legacy routes keep the `GET, POST`-only `405` with `Allow: GET, POST`.
- The web UI incident create/close flows continue to use the legacy form
  routes; they were not migrated in this change.

Static (non-interactive) mode is unchanged: no server is started to serve
static files and no v1 API exists there.
