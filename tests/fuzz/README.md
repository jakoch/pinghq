# Fuzzing

Coverage-guided fuzzing for the input-parsing public API of pinghq, using
[libFuzzer](https://llvm.org/docs/LibFuzzer.html) with AddressSanitizer. libFuzzer
ships with Clang (`libclang_rt.fuzzer-*`), so no vcpkg dependency is needed.
The `LLVMFuzzerTestOneInput` entry points are engine-agnostic: AFL++ can drive
the same binaries/corpus (`afl-fuzz ... @@` style wrappers) if desired.

## Fuzzed input-accepting methods

| Harness | Method | Header | What is parsed |
|---|---|---|---|
| `fuzz_config` | `Config load_config(std::filesystem::path const &)` | `src/core/config/Config.h` | Whole JSON config document: services, web, auth, alerts, flap, incidents, history; every shape/range validator runs on the bytes. |
| `fuzz_config_form` | `ConfigValidation validate_from_form(std::map<std::string, std::string> const &)` | `src/core/config/Config.h` | Config UI form map: section detection plus integer, enum, URL, CIDR and credential validation. Input is treated as an `application/x-www-form-urlencoded` body. |
| `fuzz_base64url` | `std::string OidcHelper::base64url_decode(std::string_view)` | `src/core/auth/OidcHelper.h` | base64url lexing of JWT segments and JWK parameters (invalid characters, lengths, trailing bits). |
| `fuzz_id_token` | `OidcHelper::IdTokenValidation OidcHelper::validate_id_token(id_token, expected_issuer, expected_audience, expected_nonce, jwks_json)` | `src/core/auth/OidcHelper.h` | JWT split, base64url decoding, header/payload JSON, JWKS JSON, RSA key construction and signature/claim verification. The five arguments are `\n`-separated in one input. |
| `fuzz_timestamp` | `std::optional<std::time_t> parse_utc_timestamp(std::string_view)` | `src/core/analytics/Analytics.h` | The fixed `YYYY-MM-DDTHH:MM:SSZ` timestamp format. |
| `fuzz_timestamp` | `bool parse_analytics_window(from_input, to_input, AnalyticsWindow&, std::string&)` | `src/core/analytics/Analytics.h` | Window defaults and ordering of two timestamps; `from` and `to` are `\n`-separated. |
| `fuzz_cli` | `std::optional<std::string> cli_version_output(std::vector<std::string> const &)` | `src/app/cli.h` | argv scanning for version flags. argv entries are NUL-separated in one input. |
| `fuzz_cli` | `std::filesystem::path cli_config_path(std::vector<std::string> const &)` | `src/app/cli.h` | argv scanning for the first positional config path. |

The API surface was reviewed for other string-accepting entry points. Not
fuzzed here, on purpose:

- `WebServer` HTTP handling: the wire parser is mongoose; our layer needs a
  live socket and is covered by `tests/unit/test_webserver.cpp` instead.
- `check_http/tcp/icmp/custom` and `AlertManager` delivery: network, process and
  shell side effects.
- `AuthManager::authenticate` / `change_password`: Argon2 verification is far
  too slow for in-process fuzzing (covered by `tests/unit/test_auth.cpp`).
- `SqliteDb::exec/execute/query`: SQL text is produced internally, not supplied
  by an untrusted caller.

## Layout

```
tests/fuzz/
├── CMakeLists.txt          # fuzz targets, wired into the top-level build
├── fuzz_input.h            # shared input splitting helpers and size cap
├── fuzz_*.cpp              # one LLVMFuzzerTestOneInput per target
├── corpus/<target>/        # seed inputs (plain files, committed)
└── dictionaries/           # libFuzzer dictionaries per target
```

## Build and run

The quickest path is the wrapper script, which configures, builds and runs the
targets with their seed corpus and dictionaries (findings land in `out/fuzz/`):

```sh
./build-tools/fuzz.sh                  # all targets, 30 s each
./build-tools/fuzz.sh fuzz_config 120  # one target for two minutes
```

The dedicated preset instruments `pinghq_core` with SanitizerCoverage and
AddressSanitizer and links each fuzz target with the libFuzzer runtime. To drive
CMake directly:

```sh
cmake --preset clang22-x64-linux-fuzz
cmake --build --preset clang22-x64-linux-fuzz
```

Run a target for a bounded time (the first corpus directory is also where new
inputs are written back):

```sh
./out/build/clang22-x64-linux-fuzz/tests/fuzz/fuzz_config \
    tests/fuzz/corpus/fuzz_config \
    -dict=tests/fuzz/dictionaries/config.dict \
    -max_total_time=60
```

Other useful invocations:

```sh
# Reproduce a saved artifact (crash-<sha1>, timeout-<sha1>, oom-<sha1>).
./out/build/clang22-x64-linux-fuzz/tests/fuzz/fuzz_config crash-abc123

# Run every seed once, as a regression check (no fuzzing).
./out/build/clang22-x64-linux-fuzz/tests/fuzz/fuzz_config tests/fuzz/corpus/fuzz_config -runs=0

# Parallel workers sharing one corpus.
./out/build/clang22-x64-linux-fuzz/tests/fuzz/fuzz_config tests/fuzz/corpus/fuzz_config \
    -dict=tests/fuzz/dictionaries/config.dict -jobs=8 -workers=8 -max_total_time=600

# Minimize/merge a corpus into a new directory.
mkdir -p /tmp/minimized
./out/build/clang22-x64-linux-fuzz/tests/fuzz/fuzz_config -merge=1 /tmp/minimized tests/fuzz/corpus/fuzz_config
```

Artifacts are written to the working directory by default; use
`-artifact_prefix=tests/fuzz/artifacts/` to keep the source tree clean (the
directory is not created automatically).

## CI

`.github/workflows/fuzz.yml` builds the fuzz preset on pull requests and runs
every target for a bounded time. The working corpus (`out/fuzz/corpus`) is
restored and saved with `actions/cache`, so coverage found by CI accumulates
between runs instead of disappearing with the runner. Crash artifacts are
uploaded on failure.

To fold the accumulated CI/local corpus back into the committed seeds, run:

```sh
./build-tools/fuzz-merge.sh              # all targets
./build-tools/fuzz-merge.sh fuzz_config  # one target
```

It calls libFuzzer with `-merge=1`, so only inputs that add coverage are
copied into `tests/fuzz/corpus/<target>`; the corpus stays small and
reviewable. Long-running fuzzing still belongs on a dev machine or a dedicated
service - CI is the regression gate.

## Harness conventions

- Every target tolerates empty, huge and malformed input; inputs above
  `pinghq_fuzz::kMaxInputBytes` (64 KiB) are ignored to keep the sanitizer
  build fast.
- Targets always return `0`. Rejecting an input is the normal result for a
  parser, so it must not be reported as a failure. Returning `-1` would tell
  libFuzzer not to keep the input in the corpus.
- APIs that signal invalid input with an exception are called inside a
  `try`/`catch` in the harness; anything else escaping is a real finding.
- Multi-argument APIs are fed from one input by splitting it: `\n` for
  `fuzz_id_token`/`fuzz_timestamp`, NUL for `fuzz_cli`.
- Harnesses must be deterministic and leave no global state behind. The config
  target writes its input to one temp file per process and removes it after
  each run.

## Adding a target

1. Add `fuzz_<area>.cpp` with `extern "C" int LLVMFuzzerTestOneInput(const uint8_t*, size_t)`.
2. Append the name to `PINGHQ_FUZZ_TARGETS` in `tests/fuzz/CMakeLists.txt` and to
   the `clang22-x64-linux-fuzz` build preset in `CMakePresets.json`.
3. Optionally add seeds under `corpus/fuzz_<area>/` and a dictionary under
   `dictionaries/`.
4. Rebuild with the fuzz preset and run it for a minute to confirm it starts
   with a non-zero `cov:` count.
