# Implemented Standards

This page records which security and quality standards the project actually
follows, and how each one is enforced. It is a status list, not a claim of
certification: an entry marked *partial* means the named practices are in use
but the full standard has not been audited.

| Standard | Status | How it is applied |
|---|---|---|
| OWASP ASVS 5.0 | assessed | All 345 requirements reviewed against the current surface; remaining work items are tracked in `asvs-security.md`. Crypto inventory: `docs/crypto-inventory.md`, API surface: `docs/rest-api.md`. |
| SEI CERT C++ | adopted | `clang-tidy` runs the `cert-*` check family (see `.clang-tidy`) plus `clang-analyzer-*` and `cppcoreguidelines-*`; findings are fixed, not silenced. |
| NIST SSDF (SP 800-218) | adopted (process) | Code review, CI on every platform, pinned dependencies, SBOM, dependency updates, fuzzing and sanitizers (details below). |
| CWE Top 25 | covered indirectly | The clang-tidy/analyzer checks that map to the C++ CWEs (out-of-bounds write, use-after-free, integer overflow, injection, unchecked input) run in the `cert-*`/`clang-analyzer-*`/`bugprone-*` families. |
| CISA/NSA memory safety | adopted | C++23 with RAII and standard containers; no manual `new`/`delete`; ownership by value/`std::unique_ptr`; ASan/UBSan/TSan presets and libFuzzer targets for memory-safety regressions. |
| OWASP API Security Top 10 | scanned | Authenticated ZAP scan of the admin UI and REST API in CI (`.github/workflows/zap.yml`); the admin/API pages are seeded explicitly, High-risk alerts fail the job, and a missing report, empty site list or missing `/admin/` evidence also fails it. Stateful authorization testing (RESTler-style) is not covered. Category-by-category mapping and remaining gaps: `docs/api-top10.md`. |
| OWASP Top 10 (web) | scanned | Same authenticated ZAP scan; reports are CI artifacts. |
| ISO/IEC 25010 (quality model) | mapped | Quality characteristics are mapped to concrete gates and evidence in [Quality model](#quality-model-isoiec-25010) below. |
| ISO/IEC/IEEE 29119 (testing) | documented | Levels, environments, data, entry/exit criteria and gaps are in `docs/test-plan.md`; the automation itself is listed in [What enforces this](#what-enforces-this). |
| MISRA C++ | not applied | Only relevant for safety-critical/embedded deployment; this is a monitoring service. |

## What enforces this

| Practice | Where |
|---|---|
| Static analysis (CERT, analyzer, cppcoreguidelines) | `.clang-tidy`, `build-tools/tidy.sh`, `build-tools/cppcheck.sh` |
| Style and formatting | `.clang-format`, `CPPLINT.cfg`, `build-tools/cpplint.sh`, `build-tools/format.sh` |
| Warnings as errors | `cmake/SetupCompiler.cmake` |
| Sanitizers (ASan, UBSan, TSan) | `SANITIZE_ADDRESS` / `SANITIZE_UNDEFINED` / `SANITIZE_THREAD`, presets `clang22-x64-linux-dbg-{asan,ubsan,tsan}` |
| Fuzzing (libFuzzer) | `tests/fuzz/`, `build-tools/fuzz.sh`, `.github/workflows/fuzz.yml` |
| Dynamic web/API scan (OWASP ZAP) | `build-tools/zap-scan.sh` (gate plus `--self-test` against `build-tools/zap/fixtures/`), `build-tools/zap/plan.yaml.template`, `.github/workflows/zap.yml` |
| Test coverage with a ratchet | `build-tools/coverage.sh`, `build-tools/coverage-gate.sh`, `.coverage-baseline.json` |
| Software bill of materials (CycloneDX) | `build-tools/sbom.sh`, artifact from `build-on-linux.yml` |
| Dependency updates | `.github/dependabot.yml` (vcpkg baseline, GitHub Actions) |
| Pinned dependencies | `vcpkg.json` (`builtin-baseline`) |
| CI on all supported platforms | `.github/workflows/` (Linux x64/ARM64, Windows x64/ARM64) |
| Vulnerability reporting | `SECURITY.md` |

## Quality model (ISO/IEC 25010)

The characteristics of the 2011 edition mapped to what this project actually
measures. A characteristic without a gate is listed as unmeasured rather than
claimed.

| Characteristic | Evidence / gate |
|---|---|
| Functional suitability | Catch2 unit and integration tests (full suite in CI); fuzz targets for input parsing. |
| Performance efficiency | Benchmarks in `tests/benchmark` (separate binary); engine and check latency recorded in check history. No latency or memory budget is enforced yet. |
| Compatibility | CI matrix: Linux x64/ARM64, Windows x64/ARM64; container image built and smoke-tested. |
| Usability (interaction capability) | Web/REST tests cover the admin flows and API contracts; `docs/user-guide/`. No usability testing with real users. |
| Reliability | libFuzzer targets, ASan/UBSan/TSan presets, retry/queue tests, container `HEALTHCHECK`, coverage ratchet. |
| Security | OWASP ASVS assessment, SEI CERT C++ via clang-tidy, CWE-mapped analyzers, SBOM, dependency updates, authenticated ZAP scan, `SECURITY.md`. |
| Maintainability | `clang-tidy`/`cppcheck`/`cpplint`/`clang-format` gates, coverage floors and ratchet, modular `src/core/<domain>` layout. |
| Portability | CMake presets and vcpkg triplets per platform; platform code isolated in per-OS translation units (e.g. `PingPosix.cpp` / `PingWindows.cpp`). |

## Known gaps

- cppcheck's CERT addon is not shipped by the pinned PyPI package, so CERT
  rules are enforced through clang-tidy only.
- The ZAP scan does not do stateful authorization testing (a RESTler-style
  multi-user fuzzer would be needed for BOLA/BFLA coverage).
