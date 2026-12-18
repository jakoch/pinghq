#!/usr/bin/env bash
# -----------------------------------------------------------------------------
# coverage.sh - produce an LLVM source-based coverage report for all_tests.
#
# Configures and builds the clang22-x64-linux-dbg-cov preset with LLVM profile
# instrumentation, runs the test suite through ctest while collecting .profraw
# profiles, and merges them with llvm-profdata-22. It then writes a text summary
# plus JSON and HTML reports to out/coverage/<preset>/ (the JSON export feeds
# build-tools/coverage-gate.sh). Requires llvm-profdata-22 and llvm-cov-22 on
# PATH.
#
# Usage:
#   ./build-tools/coverage.sh
#
# Examples:
#   ./build-tools/coverage.sh
#   ./build-tools/coverage.sh && ./build-tools/coverage-gate.sh
# -----------------------------------------------------------------------------
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "$ROOT"

PRESET="clang22-x64-linux-dbg-cov"
BINARY_DIR="$ROOT/out/build/$PRESET"
PROFILE_DIR="$BINARY_DIR/coverage"
REPORT_DIR="$ROOT/out/coverage/$PRESET"
PROFDATA="$PROFILE_DIR/coverage.profdata"
TEST_BIN="$BINARY_DIR/all_tests"

rm -rf "$PROFILE_DIR" "$REPORT_DIR"
mkdir -p "$PROFILE_DIR" "$REPORT_DIR"

cmake --preset "$PRESET"
LLVM_PROFILE_FILE="$PROFILE_DIR/%m.profraw" cmake --build --preset "$PRESET" --target all_tests
LLVM_PROFILE_FILE="$PROFILE_DIR/%m.profraw" ctest --test-dir "$BINARY_DIR" --output-on-failure

mapfile -d '' raw_profiles < <(find "$PROFILE_DIR" -maxdepth 1 -name '*.profraw' -print0)
if (( ${#raw_profiles[@]} == 0 )); then
  echo "coverage: no .profraw profiles were produced" >&2
  exit 1
fi

llvm-profdata-22 merge -sparse "${raw_profiles[@]}" -o "$PROFDATA"

echo "=== llvm-cov-22 report ($PRESET) ==="
# The "Branches" column is the gating metric; lines/functions are report-only.
llvm-cov-22 report "$TEST_BIN" -instr-profile="$PROFDATA"

# Machine-readable export (per-file segment detail) for scripting or a
# future coverage gate.
llvm-cov-22 export "$TEST_BIN" -instr-profile="$PROFDATA" \
  > "$REPORT_DIR/coverage.json"

llvm-cov-22 show "$TEST_BIN" -instr-profile="$PROFDATA" \
  -format=html -output-dir="$REPORT_DIR"

echo "coverage: HTML report written to $REPORT_DIR"
echo "coverage: JSON export written to $REPORT_DIR/coverage.json"
