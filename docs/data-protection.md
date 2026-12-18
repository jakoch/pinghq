# Data protection

What pinghq processes, how it is classified, and the protection each level
gets. Covers ASVS V14 work items (#194, #195, #197) in `asvs-security.md`.
Cryptographic details live in `docs/crypto-inventory.md`.

## Classification

| Level | Data | Where it lives |
|---|---|---|
| **Secret** | User password hashes, session and CSRF tokens, OIDC client secrets, SMTP credentials, webhook URLs (they often embed tokens), bootstrap and temporary passwords | `pinghq.db`, `config.json`, `initial_admin_password` |
| **Sensitive** | Incident descriptions, service targets and URLs, check results, client IPs and usernames in logs | `pinghq.db`, `check_history.db`, stderr |
| **Public** | Status page and JSON, metrics, incident status | HTTP responses, `status.json` / `status.html` |

## Requirements per level

**Secret**
- Never logged and never rendered: config forms mask them, JSON export
  redacts them, logs carry only service ids and sanitized errors.
- Stored owner-only: files `0600` inside a `0700` data directory.
- Sent only in request bodies or headers (never URLs), or over TLS.
- Short-lived where possible: sessions 30 minutes absolute; the bootstrap
  password is one-time.
- Changing them requires an admin session and, for sensitive operations,
  step-up re-verification.

**Sensitive**
- Requires a session and a role (`viewer` read, `operator` incidents,
  `admin` config/users); never exposed on the public endpoints.
- Retained per configuration: check history 90 days and 100k rows per service
  by default, incidents 90 days / 1000 closed.
- Log fields are control-character-stripped and capped at 200 bytes.

**Public**
- Intentionally anonymous and read-only: aggregate status, per-service state
  without error internals beyond the configured messages.

## Retention summary

| Data | Default retention |
|---|---|
| Sessions | 30 minutes absolute |
| Check history | 90 days, 100k rows per service, hourly cleanup |
| Incidents | 90 days / 1000 closed, hourly cleanup |
| Config backups | Left in the data directory until the operator removes them |

## Known gaps

- No encryption at rest: confidentiality relies on OS permissions and
  filesystem ACLs (documented in `docs/crypto-inventory.md`).
- Session tokens are stored as-is in the `sessions` table; a database copy
  exposes live sessions for at most their 30-minute lifetime. Hashing at rest
  is a possible hardening.
- Backups and log shipping inherit the deployment's protection; pinghq does
  not manage them.
