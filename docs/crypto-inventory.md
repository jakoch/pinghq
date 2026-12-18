# Cryptographic inventory

This is the maintained inventory required by ASVS V11.1. It covers every
cryptographic primitive, key and secret in pinghq, where it is used, and how
it can be migrated. Regenerate the dependency SBOM with
`./build-tools/sbom.sh > sbom.cdx.json`.

## Primitives

| Primitive | Implementation | Parameters / purpose | Location |
|---|---|---|---|
| Argon2id | libargon2 (`argon2id_hash_encoded`/`argon2id_verify`) | t=2, m=16 MiB, p=1, 32-byte hash, 16-byte per-hash salt; user password hashing | `src/core/auth/AuthManager.cpp` |
| SHA-256 | OpenSSL EVP | PKCE `S256` (base64url) | `OidcHelper.cpp` |
| RSA-SHA256 (RS256) | OpenSSL EVP | OIDC ID-token signature verification against provider JWKS; single-entry algorithm allowlist | `src/core/auth/OidcHelper.cpp` |
| OS CSPRNG | `/dev/urandom`, `BCryptGenRandom` | session tokens (256-bit), CSRF/state/nonce/PKCE (128-256 bit), Argon2 salts, bootstrap and temporary passwords | `AuthManager.cpp`, `OidcHelper.cpp`, `WebServer.cpp` |
| TLS 1.2/1.3 | Mongoose TLS over OpenSSL | outbound OIDC discovery/token/JWKS only; system CA bundle and hostname verification | `src/core/auth/OidcHelper.cpp` |

## Key material and secrets

| Secret | Protection | Location |
|---|---|---|
| User password hashes | Argon2id PHC strings in SQLite, DB file 0600 in a 0700 dir | `<data_dir>/pinghq.db` |
| Session tokens | 256-bit random, stored as-is in SQLite (no hashing at rest yet); 30-minute absolute expiry, deleted on logout or credential change | `sessions` table |
| CSRF tokens | 128-bit random, stored per session | `sessions` table |
| OIDC client secrets, SMTP credentials, webhook URLs | JSON config, file 0600, dir 0700 | `<data_dir>/config.json` |
| Bootstrap / temporary passwords | random, owner-only file 0600, removed or shown once | `<data_dir>/initial_admin_password`, response body |

No application signing key exists: sessions are opaque reference tokens
validated against SQLite, not self-contained tokens. Inbound TLS is terminated
by the reverse proxy in the documented deployment and is not handled by
pinghq.

## Not used

- No symmetric encryption of data at rest (confidentiality relies on OS
  permissions; SQLite content is plaintext).
- No MD5, SHA-1, ECB, or custom crypto.
- No JSON Web Tokens issued by pinghq (ID tokens are only consumed).

## Rotation

| Secret | How to rotate | Suggested cadence |
|---|---|---|
| Admin password | `/admin/password` (current password required; drops every session) | Quarterly, on staff change, or at any suspicion |
| OIDC client secret, SMTP password, webhook URL | Change at the provider, then edit the config (admin UI or file); restart if the section requires it | Quarterly or on leak |
| Session tokens | Re-login; sessions expire after 30 minutes and a password change revokes all of them | Automatic, 30 min |
| CSRF tokens | Issued per session; rotate by re-login | With the session |
| Bootstrap password | One-time; the file is deleted after the first password change | Never reusable |
| Config backups | Contain the same secrets as `config.json` (0600 in the data dir); delete old `.bak.*` files | After each confirmed config change |

## Key management and agility

pinghq generates no long-lived signing or encryption keys. The key-like
material is: Argon2id password hashes (one-way, per-hash salt), random session
and CSRF tokens, and the operator-supplied OIDC/SMTP/webhook secrets. Handling
follows NIST SP 800-57 in spirit: single owner (the operator), owner-only
storage, documented rotation (above), shortest practical lifetime for tokens,
and immediate invalidation on credential change.

Agility: algorithm and parameter constants are grouped at the top of
`AuthManager.cpp`, session tokens are opaque references (so the token format
can change by dropping sessions), OIDC signature algorithms come from a
single-entry RS256 allowlist, and TLS uses the OpenSSL defaults from the
dependency. Replacing a primitive means changing one module plus this
inventory.

Post-quantum migration: Argon2id (password hashing) and random tokens are not
affected by quantum attacks. RS256 ID-token verification depends on the OIDC
provider's keys, and outbound TLS on OpenSSL - both migrate by upgrading the
provider/dependency, not by a pinghq code change. No post-quantum primitive is
claimed today.

## Migration path

- Algorithm and parameter constants are grouped at the top of
  `AuthManager.cpp`; PHC-encoded password hashes allow re-hashing on the next
  password change.
- Session-token hashing can be migrated by dropping all sessions
  (`DELETE FROM sessions`), which only forces re-login.
- CSP hashes are computed at startup from the script constants, so they follow
  any script change automatically.
- OIDC algorithm agility is bounded by the RS256 allowlist in
  `OidcHelper.cpp`; extending it requires adding the algorithm to the JWKS
  selection and the signature verification switch together.
