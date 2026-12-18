
# Project

pinghq is a C++23 service status monitor.

- `src/app` - CLI and entry point
- `src/core/<domain>` - config, check, queue, scheduler, web, auth, history, incident, status, storage, analytics
- `tests/unit` - Catch2 tests (single `all_tests` binary)
- `tests/benchmark` - Catch2 benchmarks (separate `benchmarks` binary)
- `tests/fuzz` - libFuzzer targets
- `build-tools` - build, QA, coverage and fuzzing scripts
- `deploy` - Dockerfile, compose file, Caddy config
- `cmake/presets` - CMake presets

# Tools

- Use ripgrep (rg) to efficiently search.
- Use hyperfine for performance measurements.

# Development Workflow

## Build

Always build using the CMake Preset "clang22-x64-linux-dbg-cov":

```
cmake --preset clang22-x64-linux-dbg-cov
cmake --build --preset clang22-x64-linux-dbg-cov
```

## Test

- Full suite: `ctest --test-dir out/build/clang22-x64-linux-dbg-cov --output-on-failure`
  or `./out/build/clang22-x64-linux-dbg-cov/all_tests`.
- Subset by test name: `./out/build/clang22-x64-linux-dbg-cov/all_tests "check history*"`.
- Tests use Catch2: `CHECK(a == b)`, `REQUIRE(...)`; there is no `CHECK_EQ`.
- `benchmarks` is a separate executable and never runs in the normal suite.

## Architecture and Specification

- Create explicit specifications before implementation.
- Do not implement a specification before human approval.
- Preserve approved design documents.

## Implementation

- Use Superpowers for implementation workflows.
- Use brainstorming for substantial design decisions.
- Use writing-plans for implementation planning.
- Use test-driven-development for code changes.
- Follow red-green-refactor.
- Use subagent-driven-development when appropriate.
- Do not skip failing tests or required reviews.
- Write tests against the real implementation. Use mocks only as last resort.

## Code Quality

- Follow existing project conventions.
- Prefer small, focused changes.
- Avoid unnecessary dependencies.
- Write meaningful tests.
- Run relevant tests after implementation.
- Review security-sensitive changes separately.
- Run QA gates after implementation.
- Keep lines within 120 columns (`CPPLINT.cfg`); cpplint expects
  parenthesized operands, e.g. `CHECK((x) == (y))`.

## Reviews

- Use Superpowers for implementation and code reviews.
- Never treat an unverified review as completed.

## Human Approval

- Ask for approval before implementing a substantial
  architectural change.
- Ask before destructive operations.
- Do not silently change approved specifications.

## Coverage

- `build-tools/coverage.sh` writes the report to `out/coverage/clang22-x64-linux-dbg-cov/`.
- `build-tools/coverage-gate.sh` enforces the floors and the ratchet in `.coverage-baseline.json`.
- Only raise the baseline (`--update-baseline`) when coverage genuinely improved; never lower it.

## Repository Hygiene

- `out/`, `vcpkg_installed/` and generated `*_error.log` / `*.log` files are
  gitignored: never commit them.
- `build-tools/format.sh` can rewrite unrelated files; restore them unless the
  change is intentional.
- Update `README.md`, `docs/rest-api.md`, `docs/user-guide/` or
  `docs/crypto-inventory.md` when behavior or APIs change.

## CI

Workflows live in `.github/workflows/`: `qa.yml` (lint, format, TODO scan),
`build-on-linux.yml` (x64 and cpp-devbox container), `build-on-windows.yml`
(MSVC), `build-on-arm.yml` (ARM64), `fuzz.yml`.

Platforms: Linux x64, Linux ARM64, Windows x64.

## QA gates

All gates must be clean before a change is done. Fix findings; never suppress
or weaken a check to make it pass. CI runs the same set in
`.github/workflows/qa.yml`.

- `build-tools/format.sh` - format `src/` and `tests/`
- `build-tools/cppcheck.sh` -> `cppcheck_error.log`
- `build-tools/cpplint.sh` -> `cpplint_error.log`
- `build-tools/tidy.sh` -> `tidy_error.log` (needs a configured build dir)
- `shellcheck build-tools/*.sh`
- `hadolint --config deploy/.hadolint.yml deploy/Dockerfile`
- `rg -i '\b(?:TODO|FIXME|HACK|XXX)\b' src tests deploy build-tools` must be empty

Fast summary of the log-based gates:

```
cd /workspaces/pinghq && bash build-tools/cppcheck.sh >/dev/null 2>&1; echo "cppcheck:$(wc -c < cppcheck_error.log)"; bash build-tools/cpplint.sh >/dev/null 2>&1; echo "cpplint:$(wc -c < cpplint_error.log)"; bash build-tools/tidy.sh >/dev/null 2>&1; echo "tidy exit=$? lines=$(wc -l < tidy_error.log)"
```
