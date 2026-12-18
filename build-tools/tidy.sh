#!/usr/bin/env bash

# -----------------------------------------------------------------------------
# clang-tidy helper
#
# Purpose
# - Run clang-tidy with the project's compile database and repo file layout.
# - Support full-repo checks or a focused single-file check.
# - Analyze only translation units from the compilation database; headers are
#   covered through HeaderFilterRegex.
#
# Requirements
# - A configured build directory at ./out/build/clang22-x64-linux-dbg-cov
#   containing compile_commands.json.
# - clang-tidy version 17 or newer available on PATH (or via CLANG_TIDY env).
#
# Usage
# - ./build-tools/tidy.sh
#     Runs clang-tidy on tracked translation units under src/ and tests/
#     that are present in the compilation database.
# - ./build-tools/tidy.sh path/to/file.cpp
#     Runs clang-tidy only on the provided file, if it is a compilation database entry.
#
# By default the script looks for the build directory at
#    ./out/build/clang22-x64-linux-dbg-cov
# This can be overridden by setting the BUILD_DIR environment variable, e.g.:
#    BUILD_DIR=/path/to/build ./build-tools/tidy.sh
#
# Notes
# - This script discovers a compatible clang-tidy binary in this order:
#   CLANG_TIDY env var, then clang-tidy-22/20/19/18/17 fallbacks.
# - Exit code is propagated from clang-tidy.
# -----------------------------------------------------------------------------

set -euo pipefail

if [[ $# -gt 1 ]]; then
  echo "Usage: $0 [FILE]"
  exit 1
fi

PRESET="clang22-x64-linux-dbg-cov"

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="${SCRIPT_DIR}/.."
# Allow overriding build directory via env var BUILD_DIR for CI or local presets.
BUILD_DIR="${BUILD_DIR:-${REPO_ROOT}/out/build/${PRESET}}"
COMPILE_COMMANDS="${BUILD_DIR}/compile_commands.json"

# Ensure compile database exists.
if [[ ! -f "$COMPILE_COMMANDS" ]]; then
  echo "Please run CMake configure first to generate compile_commands.json in ${BUILD_DIR}."
  exit 1
fi

# Check binary exists and is version >=17.
check_tidy_version() {
  local binary="$1"
  if command -v "$binary" >/dev/null 2>&1; then
    local version
    local major
    version=$("$binary" --version)
    major=$(echo "$version" | sed -nE 's/.*version ([0-9]+).*/\1/p')
    if [[ -n "$major" && "$major" -ge 17 ]]; then
      echo "$binary"
      return 0
    fi
  fi
  return 1
}

CLANG_TIDY=${CLANG_TIDY:-clang-tidy}

# Pick first compatible clang-tidy.
if ! CLANG_TIDY=$(check_tidy_version "$CLANG_TIDY") \
  && ! CLANG_TIDY=$(check_tidy_version "clang-tidy-22") \
  && ! CLANG_TIDY=$(check_tidy_version "clang-tidy-20") \
  && ! CLANG_TIDY=$(check_tidy_version "clang-tidy-19") \
  && ! CLANG_TIDY=$(check_tidy_version "clang-tidy-18") \
  && ! CLANG_TIDY=$(check_tidy_version "clang-tidy-17"); then
  echo "clang-tidy not found. Install clang-tidy version >=17."
  exit 1
fi

echo "Using $($CLANG_TIDY --version | head -n 1)"

cd "$REPO_ROOT"

# Single file mode or default repo scan.
if [[ $# -eq 1 ]]; then
  if [[ ! -f "$1" ]]; then
    echo "File not found: $1"
    exit 1
  fi
  mapfile -t candidates < <(printf '%s\n' "$1")
else
  mapfile -t candidates < <(
    git ls-files 'src/**/*.cpp' 'src/**/*.h' 'src/**/*.hpp' 'tests/unit/**/*.cpp' 'tests/unit/**/*.h'
  )
fi

# Only analyze translation units that have a compile command. Running clang-tidy
# on a header (or any other file absent from compile_commands.json) makes it fall
# back to a bare compiler command, which misses -std=gnu++20, -D flags and the
# real include paths and produces parse errors and bogus diagnostics. Headers
# are still analyzed through the translation units that include them.
file_list=$(mktemp)
trap 'rm -f "$file_list"' EXIT
python3 - "$COMPILE_COMMANDS" "${candidates[@]}" > "$file_list" <<'PY'
import json
import os
import sys

compile_commands, *candidates = sys.argv[1:]
with open(compile_commands, encoding="utf-8") as stream:
    known = {os.path.realpath(entry["file"]) for entry in json.load(stream)}
for candidate in candidates:
    if os.path.realpath(candidate) in known:
        print(candidate)
PY
mapfile -t files < "$file_list"

if [[ ${#files[@]} -eq 0 ]]; then
  echo "No C++ translation units from the compilation database found to analyze."
  exit 0
fi

# Do not pass compiler flags after `--`: when only these partial flags are
# supplied, the project's language standard, definitions and include paths from
# the compile command are lost, producing parse errors and bogus diagnostics.
"$CLANG_TIDY" -p "$BUILD_DIR" "${files[@]}" > "$REPO_ROOT/tidy_error.log" 2> "$REPO_ROOT/tidy.log"
