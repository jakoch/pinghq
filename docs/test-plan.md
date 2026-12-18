# Test Plan

A concise, living test plan following the structure of ISO/IEC/IEEE 29119-3.
It describes what we test, where, with which data, and when a change is
considered tested. It is a plan, not a certificate: the last section lists what
is not covered.

## Scope

The pinghq monitoring service: check engine (HTTP/TCP/ICMP/CUSTOM), scheduler,
storage (SQLite incident and check-history databases), alerting (webhook and
SMTP through libcurl), the web UI and the `/api/v1` REST API, authentication
(local, TOTP, OIDC), incidents, analytics and the container deployment.

## Test levels and types

| Level | What | Where |
|---|---|---|
| Unit | Individual functions and classes: config parsing, renderers, checkers, auth, storage, scheduler, queue, flap detection, alert delivery through an injected transport, ICMP packet helpers. | `tests/unit/*.cpp` (one `all_tests` binary) |
| Integration | Components against real collaborators: web server against SQLite and a live socket, engine end to end with a local HTTP server, ICMP against loopback. | same binary |
| System (container) | The shipped image: Docker healthcheck, `pinghq --healthcheck`, an ICMP service reporting `up` in `status.json`. | `deploy/smoke-test.sh` in container CI |
| Security (dynamic) | Authenticated OWASP ZAP scan of the admin UI and the OpenAPI-described API, gated on High-risk alerts. | `build-tools/zap-scan.sh` in `.github/workflows/zap.yml` |
| Fuzzing | Config parsing, form parsing, base64url, timestamps, ID tokens, CLI arguments. | `tests/fuzz/` (libFuzzer) |
| Performance | Engine, storage, rendering, scheduler and queue benchmarks. | `tests/benchmark` (separate binary, not part of the suite) |
| Static analysis | clang-tidy (CERT, analyzer, cppcoreguidelines), cppcheck, cpplint, clang-format. | `build-tools/*.sh`, CI |

## Environments

- **Development**: `clang22-x64-linux-dbg-cov` preset (coverage instrumentation).
- **CI build/test**: Linux x64 (Clang 20, GCC 14), Linux ARM64, Windows x64 and ARM64 (MSVC), plus the cpp-devbox container with Clang 22 / GCC 16.
- **Sanitizers**: ASan, UBSan and TSan presets, run on demand (not in the default CI gate).
- **Container**: Debian-based runtime image, UID 10001, read-only root filesystem, `/data` volume.

## Test data

Every test creates its own temporary directories and files (unique names) and
cleans them up; the databases are in-memory or temp-file SQLite. The container
smoke test and ZAP scan use a throwaway `/data` volume with a generated
bootstrap password. No production data is ever used.

## Entry and exit criteria

A change enters testing when it builds on Linux with warnings-as-errors.
It exits (is mergeable) when:

- the full Catch2 suite passes (`ctest`),
- `format.sh`, `cppcheck.sh`, `cpplint.sh` and `tidy.sh` are clean,
- the coverage gate passes (`build-tools/coverage-gate.sh`: floors plus ratchet),
- the container smoke test passes when the image or deployment changes,
- the ZAP scan shows no High-risk alerts when the web surface changes.

Windows/ARM64 builds and the ZAP scan are verified by CI when it runs; a local
Linux run cannot prove them.

## Automation and reporting

Everything above is automated in `.github/workflows/` (`qa.yml`,
`build-on-linux.yml`, `build-on-arm.yml`, `build-on-windows.yml`, `fuzz.yml`,
`container.yml`, `zap.yml`). Test output is Catch2 on the console; CTest is the
runner; the ZAP HTML/JSON reports and the SBOM are uploaded as artifacts.

## Not covered

- No live SMTP round trip (mail building and option mapping are unit-tested).
- No Windows runtime testing here - Windows CI is the verifier.
- No browser-driven UI testing (no JavaScript executed by the spider either).
- No usability testing with real users, and no enforced performance budgets.
- No stateful multi-user authorization fuzzing of the API (RESTler-style).
- The ZAP scan's authenticated-coverage evidence must be inspected on the first
  CI runs (see the ZAP design document).
