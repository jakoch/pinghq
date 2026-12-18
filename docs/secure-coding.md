# Secure coding and architecture notes

Risk-focused notes for developers and operators. Covers ASVS V15 work items in
`asvs-security.md`. Resource limits are in `docs/resource-management.md`.

## Risky third-party components

| Component | Why it is risky | Mitigation |
|---|---|---|
| Mongoose | C HTTP server and client, parses untrusted network input | Exposed only through the reverse proxy; 8 KiB form cap; vcpkg-pinned; upstream-maintained |
| SQLite | Holds all persistent state | Reached only through `SqliteDb` prepared statements; no user SQL |
| libcurl / OpenSSL | Outbound TLS, SMTP, webhook | Certificate verification, no redirect following, explicit timeouts, URL validated by config |
| simdjson | Parses untrusted JSON bodies | Upstream-fuzzed; strict field allowlists in v1; fuzzing of parsers in `tests/fuzz` |
| libargon2 | Password hashing | PHC-encoded hashes, parameters grouped in `AuthManager.cpp` |
| fmt | Formatting only | Format strings are literals |

Supply chain: one pinned vcpkg baseline (`vcpkg.json`), Dependabot updates, a
CycloneDX SBOM from the same graph, and Trivy scanning of the runtime image.

## Dangerous functionality

- **CUSTOM checks execute a shell command** from the service `target`
  (`run_shell`). This is code execution by design: anyone who can edit config
  can run commands as the pinghq user (uid 10001 in the container). Admin
  config writes require a step-up-verified admin session. The configured
  timeout is not enforced for shell commands, so a slow command occupies one
  worker until it exits.
- **Config editing** changes check targets, alert webhook URLs (server-side
  SSRF from the pinghq network), SMTP credentials and OIDC endpoints. Treat
  config access as equivalent to code execution.
- **OIDC endpoints** from config are fetched over TLS from the pinghq host.

## Time-consuming or resource-demanding functionality

Checks run on a bounded worker pool; ICMP/HTTP/TCP have per-check timeouts.
CUSTOM checks are the exception above. API, login and incident creation are
rate limited, and the v1 API has a global per-address limit. Availability
defenses and every bounded resource are listed in `docs/resource-management.md`:
failures degrade a feature (history disables itself, alerts log and retry, OIDC
returns `502`) without stopping monitoring.

## Production surface

The runtime image contains only the `pinghq` binary, libstdc++ and CA
certificates. Tests, benchmarks and fuzz targets are separate CMake targets and
are never installed or served.

## Dependency provenance

Dependencies come only from vcpkg's registry at a pinned `builtin-baseline`;
there are no ad-hoc downloads in the build. Dependabot updates the baseline and
GitHub Actions. The SBOM is generated from the installed tree, so it matches
what ships.

## Dependency updates

Check security advisories for the vcpkg dependencies (`mongoose`, `sqlite3`,
`simdjson`, `fmt`, `argon2`) at least weekly (for example, upstream project
advisories, OSV, or Dependabot alerts). Remediate critical and high severity
advisories within 30 days and all other advisories within 90 days by updating
the affected version or baseline in `vcpkg.json` and rebuilding.

## TOCTOU notes

- Static assets: canonicalize, verify within `static_dir`, then open. A local
  attacker could swap a path in between; the root is operator-owned and the
  files served are not secret.
- Incident state changes use `SqliteDb::Transaction`, so check+update is atomic
  against other statements on the connection.
- Config writes: temp file + fsync + atomic rename (no partial file is ever
  visible).

## Cryptographic discovery

The maintained inventory (`docs/crypto-inventory.md`) plus a source search for
OpenSSL/libargon2 usage and the SBOM is the discovery mechanism for this
codebase. No automated crypto scanner is claimed.

## Outbound allowlists

There is no host allowlist by design: service targets and alert/OIDC URLs are
admin configuration, validated by scheme and host syntax. File access is
confined to `static_dir` with canonicalization.
