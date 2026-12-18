#!/usr/bin/env bash
# -----------------------------------------------------------------------------
# setup-vcpkg.sh - refresh the devcontainer vcpkg checkout and vcpkg.json baseline.
#
# Checks that CMake >= 4.3 is available (current vcpkg port scripts need it),
# installs jq when missing, moves /opt/vcpkg to the latest tag, bootstraps and
# integrates it, then rewrites builtin-baseline in vcpkg.json and verifies it
# matches that tag's commit. Needs network access, apt and root. Run it from the
# repository root.
#
# Usage:
#   ./build-tools/setup-vcpkg.sh
#
# Examples:
#   ./build-tools/setup-vcpkg.sh
# -----------------------------------------------------------------------------
set -euo pipefail

# Remember the original dir
START_DIR="$(pwd)"

# ------------------------------------------------------------------
# Ensure a CMake new enough for the vcpkg port scripts.
#
# vcpkg uses its own CMake from PATH; its port scripts need
# string(JSON ... STRING_ENCODE) (CMake 4.3, microsoft/vcpkg#53260).
# Prefer a newer CMake if installed, else fail clearly.
# Keep in sync with the gate in .github/workflows/build-on-linux.yml.
# ------------------------------------------------------------------

cmake_major_minor() {
  "$1" --version | head -1 | sed 's/cmake version //' | cut -d. -f1,2
}

is_cmake_ok() {
  local ver major minor
  ver="$(cmake_major_minor "$1")"
  major="${ver%.*}"; minor="${ver#*.}"
  [ "$major" -gt 4 ] || { [ "$major" -eq 4 ] && [ "$minor" -ge 3 ]; }
}

if ! is_cmake_ok "$(command -v cmake)"; then
  for candidate in /opt/cmake/bin/cmake /usr/local/bin/cmake; do
    if [ -x "$candidate" ] && is_cmake_ok "$candidate"; then
      candidate_dir="$(dirname "$candidate")"
      export PATH="$candidate_dir:$PATH"
      break
    fi
  done
fi

if ! is_cmake_ok "$(command -v cmake)"; then
  echo "Error: CMake >= 4.3 is required by the vcpkg port scripts" >&2
  echo "       (microsoft/vcpkg#53260). Found: $(cmake --version | head -1)" >&2
  echo "       Install a newer CMake and put it on PATH." >&2
  exit 1
fi

echo "Using $(cmake --version | head -1)"

# ------------------------------------------------------------------
# Install additional components
# ------------------------------------------------------------------

apt-get update

# Install jq if not already installed (required to update vcpkg baseline)
if ! command -v jq > /dev/null 2>&1; then
  apt-get install -y jq
fi

# ------------------------------------------------------------------
# SETUP VCPKG
# -------------------------------------------------------------------

cd /opt/vcpkg || exit 1

git fetch --tags
LATEST_VCPKG_TAG="$(git tag --sort=-creatordate | head -n 1)"
git checkout "$LATEST_VCPKG_TAG"

./bootstrap-vcpkg.sh

vcpkg integrate install

# Update VCPKG baseline in vcpkg.json

if [ -f "$START_DIR/vcpkg.json" ]; then
  BASELINE="$(git -C /opt/vcpkg rev-parse "${LATEST_VCPKG_TAG}^{commit}")"
  tmpfile="$(mktemp)"
  jq --arg baseline "$BASELINE" '. + {"builtin-baseline": $baseline}' "$START_DIR/vcpkg.json" > "$tmpfile"
  mv "$tmpfile" "$START_DIR/vcpkg.json"

  UPDATED_BASELINE="$(jq -r '.["builtin-baseline"] // empty' "$START_DIR/vcpkg.json")"
  if [ -z "$UPDATED_BASELINE" ]; then
    echo "Error: builtin-baseline missing in $START_DIR/vcpkg.json after update." >&2
    exit 1
  fi

  if [ "$UPDATED_BASELINE" != "$BASELINE" ]; then
    echo "Error: builtin-baseline ($UPDATED_BASELINE) does not match latest tag commit ($BASELINE)." >&2
    exit 1
  fi

  echo "vcpkg.json baseline was updated to latest tag $LATEST_VCPKG_TAG commit: $BASELINE"
fi

# Return to the original working dir
cd "$START_DIR" || exit 1
