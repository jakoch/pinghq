#!/usr/bin/env bash
# -----------------------------------------------------------------------------
# CPPLINT helper.
#
# Sets up a throwaway venv with uv, runs cpplint over src/ and tests/,
# and writes the usual logs. Findings do not fail the script (cpplint
# reports style issues on stderr by design).
#
# Usage:
#   ./build-tools/cpplint.sh
#   ./build-tools/cpplint.sh > cpplint.log 2> cpplint_error.log
# -----------------------------------------------------------------------------

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="${SCRIPT_DIR}/.."
cd "$REPO_ROOT"

VIRTUAL_ENV=${VIRTUAL_ENV:-/tmp/opencode/cpplint-venv}

if ! command -v uv >/dev/null 2>&1; then
  echo "Error: uv is required for cpplint.sh" >&2
  exit 1
fi

if [[ -d "$VIRTUAL_ENV" ]]; then
  echo "Using existing virtual environment: $VIRTUAL_ENV"
else
  echo "Creating virtual environment: $VIRTUAL_ENV"
  uv venv "$VIRTUAL_ENV"
fi
export PATH="$VIRTUAL_ENV/bin:$PATH"

uv pip install --quiet cpplint

cpplint --recursive src tests --config=CPPLINT.cfg > cpplint.log 2> cpplint_error.log || true

echo "Cpplint finished (details in cpplint.log / cpplint_error.log)"
