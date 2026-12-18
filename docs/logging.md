# Logging

What pinghq logs, where it goes, in which format, and how it is protected.
Covers ASVS V16 work items in `asvs-security.md`.

## Destinations

- **stderr only.** The container runtime or systemd collects it (`docker logs`);
  pinghq writes no runtime log files and ships logs nowhere.
- Access control and retention belong to the host log driver (the container
  default is a rotated local JSON file). The application itself never reads,
  rotates or deletes its logs.

## Formats

| Kind | Format |
|---|---|
| Security event | `<UTC ISO-8601 Z> pinghq security event=<e> outcome=<o> actor=<a> ip=<i> detail=<d>` |
| Request failure | `pinghq: request failed: <sanitized>` / `pinghq: v1 request failed: <sanitized>` |
| Alert delivery | `alert <channel> delivery failed for service <id>: <sanitized>` |
| Config write debug | `DEBUG write_config_atomic: ...` (pre-existing noise, no secrets) |

Every free-form value passes through `sanitize_log_field`: control characters
become spaces and each field is capped at 200 bytes, so a crafted username or
error cannot forge log lines. All timestamps are UTC (`...Z`).

## Security events

Written through `SecurityLog`:

- `login` success/failure, `login_oidc` success/failure
- `csrf` denials, `rate_limit` hits
- `logout`, `password_change` success/failure
- `reverify` success/failure
- `user_admin`: user add/delete, role change, password reset, identity add/remove

Fields: event, outcome, actor (username or identity), client IP, detail
(route or affected id). Values are never secrets.

## Not logged

Passwords, session or CSRF tokens, OIDC codes or secrets, config secret values,
request bodies, or full URLs with query strings. The config debug lines print
file paths only.

## Correlation

One event per line, `key=value` fields, UTC timestamps and the same shape for
every security event, so a log processor can parse and correlate by actor or
IP. Request-failure lines are free text after the fixed prefix.
