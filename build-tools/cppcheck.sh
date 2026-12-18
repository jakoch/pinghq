#!/usr/bin/env bash
# -----------------------------------------------------------------------------
# cppcheck.sh - static analysis of src/ and tests/ with cppcheck.
#
# Runs cppcheck with warning, style, performance and portability checks (parsed
# as C++20, since cppcheck 2.17 has no --std=c++23 yet) and captures findings in
# cppcheck.log / cppcheck_error.log. The binary comes from $CPPCHECK when set,
# else from `uv tool run cppcheck==1.5.1` when uv is available, else PATH.
# Exits with cppcheck's status.
#
# Usage:
#   ./build-tools/cppcheck.sh
#
# Examples:
#   ./build-tools/cppcheck.sh
#   CPPCHECK="cppcheck --suppress=missingIncludeSystem" ./build-tools/cppcheck.sh
# -----------------------------------------------------------------------------

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="${SCRIPT_DIR}/.."
cd "$REPO_ROOT"

# Keep this in sync with the project's QA expectations. The PyPI wheel
# cppcheck-wheel 1.5.1 bundles upstream cppcheck 2.17.1.
if [[ -n "${CPPCHECK:-}" ]]; then
  read -r -a CPPCHECK_CMD <<< "${CPPCHECK}"
elif command -v uv >/dev/null 2>&1; then
  CPPCHECK_CMD=(uv tool run --from cppcheck==1.5.1 cppcheck)
else
  CPPCHECK_CMD=(cppcheck)
fi

echo "Cppcheck version: $("${CPPCHECK_CMD[@]}" --version)"

status=0
# cppcheck 2.17 has no --std=c++23 yet; c++20 parses this codebase.
# --check-level=exhaustive suppresses the "Limiting analysis of branches"
# information messages, which would otherwise trip --error-exitcode.
"${CPPCHECK_CMD[@]}" \
    --enable=warning,style,performance,portability \
    --std=c++20 \
    --check-level=exhaustive \
    --quiet \
    --inline-suppr \
    --error-exitcode=1 \
    src tests > cppcheck.log 2> cppcheck_error.log || status=$?

echo "Cppcheck exit code: ${status} (details in cppcheck.log / cppcheck_error.log)"
exit "${status}"
