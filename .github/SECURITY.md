# Security Policy

## Supported versions

Security fixes are applied to the latest release on the `main` branch.
Older releases are not maintained; upgrade to the latest version.

## Reporting a vulnerability

Do not open a public issue for a security problem.

Report it privately through GitHub's
[private vulnerability reporting](https://docs.github.com/en/code-security/security-advisories/guidance-on-reporting-and-writing-information-about-vulnerabilities/privately-reporting-a-security-vulnerability)
on this repository ("Security" tab -> "Report a vulnerability").

Please include:

- the affected version or commit,
- a description of the issue and its impact,
- reproduction steps or a proof of concept if available,
- any suggested fix.

You can expect an acknowledgement within a few days and a status update
once the report has been triaged. Credit will be given in the advisory unless
you prefer to stay anonymous.

## Scope

Relevant reports include, but are not limited to:

- authentication, session or authorization bypass in the web UI or REST API,
- injection (command, SQL, template, header) or path traversal,
- memory-safety bugs reachable from network or config input,
- secrets leaking into logs, responses or files with wrong permissions,
- denial of service that is not simply "the configured check is slow".

## How this project is hardened

See [docs/implemented-standards.md](docs/implemented-standards.md) for the
standards and automated checks applied to the codebase.
