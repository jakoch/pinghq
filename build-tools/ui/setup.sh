#!/usr/bin/env bash
# -----------------------------------------------------------------------------
# setup.sh - install the Playwright tooling used by build-tools/ui/capture.py.
#
# Ensures uv is available (installing it with Astral's installer when it is not
# on PATH), creates out/ui-venv with uv venv and installs Playwright into it
# with uv pip. Finally it installs Chromium and its system dependencies through
# Playwright. Requires Python 3 ($PYTHON overrides the interpreter) and apt/root
# for the browser dependencies.
#
# Usage:
#   ./build-tools/ui/setup.sh
#
# Examples:
#   ./build-tools/ui/setup.sh
#   PYTHON=python3.13 ./build-tools/ui/setup.sh
# -----------------------------------------------------------------------------
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
VENV_DIR="${ROOT}/out/ui-venv"
PYTHON="${PYTHON:-python3}"

if ! command -v uv >/dev/null 2>&1; then
    echo "Installing uv"
    curl -LsSf https://astral.sh/uv/install.sh | sh
    # Make it usable in this shell; the installer updates shell profiles for future ones.
    export PATH="${XDG_BIN_HOME:-${HOME}/.local/bin}:${PATH}"
fi

if ! command -v "${PYTHON}" >/dev/null 2>&1; then
    echo "error: ${PYTHON} not found; install Python 3 first" >&2
    exit 1
fi

if [[ ! -x "${VENV_DIR}/bin/python" ]]; then
    echo "Creating virtual environment in ${VENV_DIR}"
    uv venv --python "${PYTHON}" "${VENV_DIR}"
fi

echo "Installing Playwright Python package"
uv pip install --python "${VENV_DIR}/bin/python" --quiet --upgrade playwright

echo "Installing Chromium and its system dependencies"
"${VENV_DIR}/bin/python" -m playwright install --with-deps chromium

echo
echo "Setup complete. Run the screenshot capture with:"
echo "  ${VENV_DIR}/bin/python build-tools/ui/capture.py --out out/ui-screenshots"
