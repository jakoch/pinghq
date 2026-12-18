# Session management

What pinghq does with admin sessions, and what it deliberately does not do.
Covers ASVS V7 (session management) work items in `asvs-security.md`.

## Lifetime

- A session lives **30 minutes absolute** from issue (`kSessionLifetime` in
  `AuthManager.cpp`), stored as `expires_at` in the `sessions` table.
- Activity never extends it: there is no sliding or idle timeout. An expired
  session is rejected and deleted on its next request (`validate_session`).
- `POST /logout` deletes the server-side row and clears the cookie.
- Session rows are also deleted by password change, admin password reset,
  role change and user deletion; step-up state is cleared with them.

## Concurrent sessions

- There is **no cap**: each successful login (password, OIDC or MFA-completed)
  inserts a new row and all stay valid until their own expiry. Nothing evicts
  an older session when a new one appears.
- `/admin/password` lists the signed-in user's sessions by opaque rowid (the
  token is never rendered) and can revoke one or all other sessions. Revoking
  requires step-up re-verification (`/admin/reverify`).
- Admins can revoke another user's sessions indirectly: resetting the user's
  password deletes all of them.

## Cookies

- `pinghq_session`, or `__Host-pinghq_session` when `web.secure_cookies` is on:
  `HttpOnly; SameSite=Strict; Path=/; Max-Age=1800`, `Secure` only in the
  `__Host-` mode.
- `pinghq_login_nonce` (login CSRF nonce) and `pinghq_mfa_pending` are separate,
  short-lived cookies.

## Federated (OIDC) sessions

- An OIDC login creates the **same local session** as a password login; the
  30-minute absolute lifetime applies identically.
- pinghq does **not** coordinate with the IdP session: it does not read or
  extend the IdP's lifetime, does not propagate logout to the IdP, and does
  not validate `acr`, `amr` or `auth_time`.
- Authentication strength is therefore whatever the IdP enforces. pinghq
  assumes the minimum - a single authentication factor from the IdP - when it
  makes authorization decisions (`V6.8.4` fallback). MFA at the IdP is trusted
  but not verified.
- After local expiry, re-authentication goes through the IdP again; a still
  valid IdP session may make that silent.

## Step-up re-verification

Sensitive operations (incident close, session revocation, config/user/identity
mutations) require a password re-entry valid for 5 minutes per session. See
`docs/rest-api.md` (Roles) and `docs/user-guide/README.md`.
