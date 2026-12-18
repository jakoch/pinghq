# OWASP API Security Top 10 - mapping

- Standard: OWASP API Security Top 10, 2023 edition
- Scope: the REST API (`/api/v1/*`) and the admin web surface of pinghq
- Evidence: source references as of 2026-12-14; the authenticated ZAP scan
  (`build-tools/zap-scan.sh`, `.github/workflows/zap.yml`) and the Catch2 suite

Status values: **covered** (control plus an automated check), **partial**
(control exists but a class of the risk is not tested), **gap** (no control or
no check).

| # | Category | Exposure in pinghq | Controls and evidence | Automated check | Status |
|---|---|---|---|---|---|
| API1 | Broken Object Level Authorization | Incidents and users are addressed by id; there is no per-user ownership model (single tenant, role-based) | Route-level role checks before any object lookup (`role_allows`, `src/core/web/WebServer.cpp:2855-2859`, `:3762`, `:3990`) | API 401/403 tests (`tests/unit/test_rest_api.cpp:311-340`), role tests (`tests/unit/test_users_web.cpp:123-164`) | partial |
| API2 | Broken Authentication | Session cookies, password login, OIDC, MFA | Argon2id hashes (`src/core/auth/AuthManager.cpp:195`, `:465`), HttpOnly + SameSite=Strict cookies (`WebServer.cpp:742-745`), TOTP MFA (`src/core/auth/Totp.*`), login rate limit (`AuthManager.cpp:734`, `WebServer.cpp:2774`), forced password change | `tests/unit/test_auth.cpp`, `test_totp.cpp`, `test_oauth.cpp`, rate-limit test (`test_webserver.cpp:635`), ZAP auth scan | covered |
| API3 | Broken Object Property Level Authorization | Mass assignment and secret exposure in config forms/JSON | CSRF token on every mutation, secret-field masking (`WebServer.cpp:1375-1384`), redacted JSON export (`src/core/config/Config.cpp:1049-1069`), validated config fields | Form/JSON tests (`test_config_ui.cpp`, `test_webserver.cpp`), ZAP passive rules | partial |
| API4 | Unrestricted Resource Consumption | Large form bodies, expensive queries, request floods | Form body cap (`kMaxFormBytes`, `WebServer.cpp:301`), check timeouts, bounded history query (limit 1..1000), 600 requests/minute per client address on `/api/v1/*` (bucket `api`, enforced in `WebServer::dispatch_request`), plus login and incident-creation limits (`WebServer.cpp:2774`, `:3496`) | Unit tests for the bounds and the API limit (`tests/unit/test_webserver.cpp`); ZAP active scan | covered |
| API5 | Broken Function Level Authorization | Admin/operator/viewer separation | `role_allows` (viewer < operator < admin, `WebServer.cpp:2163`), admin-only config/users/identities, operator-only incidents | `tests/unit/test_users_web.cpp:123-164`, `test_webserver.cpp:513-531` | partial |
| API6 | Unrestricted Access to Sensitive Business Flows | Config changes, incident close, user management | CSRF + role checks, security event log (`src/core/log/SecurityLog.*`) | Unit tests; no abuse-case test | partial |
| API7 | Server Side Request Forgery | Outbound URLs: service targets, webhook, SMTP, OIDC issuer | All are admin-only configuration, never unauthenticated input; libcurl with TLS verification; no URL fetcher on behalf of API callers | ZAP (no SSRF surface reachable anonymously) | covered |
| API8 | Security Misconfiguration | Headers, container, TLS | `X-Content-Type-Options`, `Referrer-Policy`, `Content-Security-Policy` with a per-response nonce (`WebServer::send_html`), HSTS at the proxy (`deploy/Caddyfile:12`), non-root runtime image (`deploy/Dockerfile:70`), healthcheck | ZAP passive rules, container smoke test | covered |
| API9 | Improper Inventory Management | API surface documentation | Versioned `/api/v1`, `docs/openapi.yaml` (+ JSON), `docs/rest-api.md`, ZAP imports the OpenAPI file | OpenAPI contract test (`tests/unit/test_api_contract.cpp`) | covered |
| API10 | Unsafe Consumption of APIs | Third-party services: OIDC discovery, SMTP, webhook targets; dependencies | Pinned vcpkg baseline (`vcpkg.json`), Dependabot, SBOM, Trivy image scan (`.github/workflows/container.yml`), TLS verification in libcurl | Trivy, fuzzing of parsers, unit tests | partial |

## Remaining gaps

1. **API1/API5 - stateful authorization testing.** ZAP runs as a single admin
   session, so it cannot exercise a lower role against another role's routes
   or objects; the role matrix is covered by unit tests only. A RESTler-style
   multi-user run would close this (already noted in
   `docs/implemented-standards.md`).
2. **API6/API3 - no abuse-case or mass-assignment test.** Property-level
   authorization is enforced by construction (validated fields, masking), not
   probed adversarially.

Notes:

- The API rate limit keys on the socket peer address, exactly like the login
  limiter. Behind a reverse proxy all clients share the proxy's bucket, and
  the ZAP active scan (single source address) can be throttled past
  600 requests/minute - coverage may drop, the gate still passes.
- The CSP authorizes inline style/script elements with a per-response nonce
  and forbids style attributes, external scripts, framing, plugins and form
  hijacking. Event handlers were moved into one nonce'd script
  (`data-confirm`); OIDC button colors are validated hex values emitted as
  classes.

## ZAP coverage notes

The scan is authenticated with a real session cookie and imports
`docs/openapi.yaml`, so it exercises the API routes as an admin. It is strong
for API2/API8/API9-style passive findings and injection checks in the active
scan; it is blind to authorization differences between roles (API1/API5),
business-flow abuse (API6) and SSRF (API7), which need targeted tests.
