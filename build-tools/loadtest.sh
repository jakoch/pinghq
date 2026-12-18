#!/usr/bin/env bash
# Repeatable HTTP load test with wrk.
#
# Starts a throwaway pinghq server (unless BASE_URL is given), runs wrk against
# the public read endpoints, and stores each report under out/loadtest/ so runs
# can be diffed. This is a system-level load test, not a micro-benchmark: the
# numbers depend on the machine and the build type (a Debug build is slow; use a
# Release preset for realistic figures).
#
# Usage:
#   ./build-tools/loadtest.sh [--base-url URL]
#
# Environment:
#   PRESET       build preset to take the binary from (default: clang22-x64-linux-dbg-cov)
#   BASE_URL     test an already running server instead of starting one
#   PORT         port for the throwaway server (default: 8099)
#   DURATION     wrk duration per endpoint (default: 10s)
#   CONNECTIONS  wrk connections (default: 50)
#   THREADS      wrk threads (default: 2)
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "$ROOT"

PRESET="${PRESET:-clang22-x64-linux-dbg-cov}"
BASE_URL="${BASE_URL:-}"
PORT="${PORT:-8099}"
DURATION="${DURATION:-10s}"
CONNECTIONS="${CONNECTIONS:-50}"
THREADS="${THREADS:-2}"

while [[ $# -gt 0 ]]; do
  case "$1" in
    --base-url)
      BASE_URL="$2"
      shift 2
      ;;
    -h|--help)
      sed -n '2,20p' "$0"
      exit 0
      ;;
    *)
      echo "usage: $0 [--base-url URL]" >&2
      exit 2
      ;;
  esac
done

command -v wrk >/dev/null 2>&1 || { echo "loadtest: wrk is required" >&2; exit 2; }
command -v curl >/dev/null 2>&1 || { echo "loadtest: curl is required" >&2; exit 2; }

REPORT_DIR="$ROOT/out/loadtest"
mkdir -p "$REPORT_DIR"
STAMP="$(date -u +%Y%m%dT%H%M%SZ)"
REPORT="$REPORT_DIR/${STAMP}.txt"

server_pid=""
workdir=""
cleanup()
{
  if [[ -n "$server_pid" ]]; then
    kill "$server_pid" 2>/dev/null || true
    wait "$server_pid" 2>/dev/null || true
  fi
  if [[ -n "$workdir" ]]; then
    rm -rf "$workdir"
  fi
}
trap cleanup EXIT

if [[ -z "$BASE_URL" ]]; then
  BINARY="$ROOT/out/build/$PRESET/pinghq"
  if [[ ! -x "$BINARY" ]]; then
    echo "loadtest: $BINARY not found; build it first (cmake --build --preset $PRESET)" >&2
    exit 2
  fi
  workdir="$(mktemp -d)"
  cat > "$workdir/config.json" <<EOF
{
  "data_dir": "$workdir/data",
  "web": {"enabled": true, "bind": "127.0.0.1", "port": $PORT},
  "services": [
    {"id": "idle", "name": "Idle", "type": "custom", "target": "exit 0",
     "interval": 3600, "timeout": 5, "failure_threshold": 2}
  ]
}
EOF
  "$BINARY" "$workdir/config.json" > "$workdir/server.log" 2>&1 &
  server_pid=$!
  BASE_URL="http://127.0.0.1:$PORT"
  ready=0
  for _ in $(seq 1 100); do
    if curl -fsS "$BASE_URL/api/v1/status" >/dev/null 2>&1; then
      ready=1
      break
    fi
    if ! kill -0 "$server_pid" 2>/dev/null; then
      echo "loadtest: server exited during startup:" >&2
      cat "$workdir/server.log" >&2
      exit 1
    fi
    sleep 0.1
  done
  if [[ "$ready" -ne 1 ]]; then
    echo "loadtest: server did not become ready at $BASE_URL" >&2
    exit 1
  fi
fi

{
  echo "# pinghq load test $STAMP"
  echo "# preset=$PRESET duration=$DURATION connections=$CONNECTIONS threads=$THREADS url=$BASE_URL"
  for endpoint in / /api/v1/status /metrics; do
    echo
    echo "== GET $endpoint =="
    wrk -t"$THREADS" -c"$CONNECTIONS" -d"$DURATION" "$BASE_URL$endpoint"
  done
} | tee "$REPORT"

echo
echo "loadtest: report written to $REPORT"
