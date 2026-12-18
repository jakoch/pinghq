#!/usr/bin/env bash
# -----------------------------------------------------------------------------
# coverage-gate.sh - enforce coverage floors and the ratchet on coverage.sh output.
#
# Reads out/coverage/<preset>/coverage.json and aggregates src/ only, since
# tests and vendored headers would inflate the number. It fails when an overall
# floor (lines, functions, branches), a per-file line floor or the ratchet in
# .coverage-baseline.json is missed. --update-baseline rewrites the baseline;
# only do that when coverage genuinely improved. Requires jq.
#
# Usage:
#   ./build-tools/coverage-gate.sh [--report FILE] [--baseline FILE] [--update-baseline]
#
# Examples:
#   ./build-tools/coverage.sh && ./build-tools/coverage-gate.sh
#   ./build-tools/coverage-gate.sh --update-baseline
# -----------------------------------------------------------------------------
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "$ROOT"

PRESET="clang22-x64-linux-dbg-cov"
REPORT="out/coverage/$PRESET/coverage.json"
BASELINE=".coverage-baseline.json"
UPDATE_BASELINE=0

# Overall floors for src/ (percent).
MIN_LINES=85
MIN_FUNCTIONS=95
MIN_BRANCHES=70
# The ratchet only fails on a real drop, not measurement noise.
RATCHET_TOLERANCE=0.5
# Per-file line floors: "path:minimum".
PER_FILE_FLOORS=(
  "src/core/auth/AuthManager.cpp:85"
  "src/core/auth/OidcHelper.cpp:75"
  "src/core/web/WebServer.cpp:80"
  # PingWindows.cpp is Windows-only; it cannot be measured on the gating platform.
  "src/core/check/PingPosix.cpp:67"
  "src/core/check/PingShared.cpp:86"
)

usage()
{
  echo "usage: $0 [--report FILE] [--baseline FILE] [--update-baseline]" >&2
}

while [[ $# -gt 0 ]]; do
  case "$1" in
    --report)
      REPORT="$2"
      shift 2
      ;;
    --baseline)
      BASELINE="$2"
      shift 2
      ;;
    --update-baseline)
      UPDATE_BASELINE=1
      shift
      ;;
    -h|--help)
      usage
      exit 0
      ;;
    *)
      usage
      exit 2
      ;;
  esac
done

command -v jq >/dev/null 2>&1 || { echo "coverage-gate: jq is required" >&2; exit 2; }
[[ -f "$REPORT" ]] || { echo "coverage-gate: missing $REPORT (run build-tools/coverage.sh first)" >&2; exit 2; }

# Aggregated src/ percentage for lines|functions|branches (regions excluded:
# they double-count expression structure and are not a useful gate).
src_percent()
{
  jq -r --arg metric "$1" --arg root "$ROOT" '
    [.data[0].files[]
     # Absolute paths, or paths rewritten by -ffile-prefix-map (…/pinghq → ""):
     # both normalize to "src/…".
     | select((.filename | ltrimstr($root) | ltrimstr("/")) | startswith("src/"))
     | .summary[$metric]
     | select(.count > 0)]
    | if length == 0 then 0
      else (map(.covered) | add) * 100 / (map(.count) | add)
      end' "$REPORT"
}

# Line coverage of one file, or "missing" when it is not instrumented.
file_percent()
{
  jq -r --arg file "$1" '
    [.data[0].files[] | select(.filename | endswith($file)) | .summary.lines.percent]
    | if length == 0 then "missing" else .[0] end' "$REPORT"
}

# Exit status only: used in if/elif conditions.
ge()
{
  jq -e -n --argjson value "$1" --argjson floor "$2" '$value >= $floor' >/dev/null
}

failures=0

printf '%-10s %8s %7s  %s\n' "metric" "value" "floor" "result"
for spec in "lines:$MIN_LINES" "functions:$MIN_FUNCTIONS" "branches:$MIN_BRANCHES"; do
  metric="${spec%%:*}"
  floor="${spec##*:}"
  value="$(src_percent "$metric")"
  if ge "$value" "$floor"; then result=PASS; else result=FAIL; failures=$((failures + 1)); fi
  printf '%-10s %7.2f%% %6s%%  %s\n' "$metric" "$value" "$floor" "$result"
done

echo
printf '%-50s %8s %7s  %s\n' "file (lines)" "value" "floor" "result"
for spec in "${PER_FILE_FLOORS[@]}"; do
  file="${spec%:*}"
  floor="${spec##*:}"
  value="$(file_percent "$file")"
  if [[ "$value" == "missing" ]]; then
    result=MISSING
    failures=$((failures + 1))
  elif ge "$value" "$floor"; then
    result=PASS
  else
    result=FAIL
    failures=$((failures + 1))
  fi
  if [[ "$value" != "missing" ]]; then
    value="$(printf '%.2f' "$value")"
  fi
  printf '%-50s %8s %6s%%  %s\n' "$file" "$value" "$floor" "$result"
done

if ((UPDATE_BASELINE)); then
  jq -n \
    --argjson lines "$(src_percent lines)" \
    --argjson functions "$(src_percent functions)" \
    --argjson branches "$(src_percent branches)" \
    '{lines: $lines, functions: $functions, branches: $branches}' > "$BASELINE"
  echo
  echo "coverage-gate: baseline written to $BASELINE"
elif [[ -f "$BASELINE" ]]; then
  echo
  printf '%-10s %8s %9s  %s\n' "metric" "value" "baseline" "result"
  for metric in lines functions branches; do
    value="$(src_percent "$metric")"
    baseline="$(jq -r --arg metric "$metric" '.[$metric]' "$BASELINE")"
    floor="$(jq -n --argjson baseline "$baseline" --argjson tolerance "$RATCHET_TOLERANCE" '$baseline - $tolerance')"
    if ge "$value" "$floor"; then result=PASS; else result=FAIL; failures=$((failures + 1)); fi
    printf '%-10s %7.2f%% %8.2f%%  %s\n' "$metric" "$value" "$baseline" "$result"
  done
fi

if ((failures > 0)); then
  echo "coverage-gate: FAILED ($failures check(s)); HTML report: out/coverage/$PRESET/index.html" >&2
  exit 1
fi
echo "coverage-gate: all checks passed"
