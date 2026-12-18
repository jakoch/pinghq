#!/usr/bin/env bash
# Runs an authenticated OWASP ZAP scan against a built pinghq image.
#
# Usage: zap-scan.sh <image> [report-dir]
#        zap-scan.sh --self-test
#
# Exits 0 only when the scan ran, ZAP reached the authenticated admin surface
# (an /admin/ URL appears in the exported URL list) and no High-risk alerts were
# reported. A missing/empty report, a failed scan or a failed authentication all
# exit non-zero.
#
# --self-test runs the report/authentication gate against the checked-in JSON
# fixtures in build-tools/zap/fixtures (no Docker needed):
#   high.json   -> exit 1 (High alert)
#   empty.json  -> exit 1 (no site entries: fail closed)
#   medium.json -> exit 0 (Medium only, admin and API URL evidence present)
# and medium.json without admin URL evidence -> exit 1,
# and medium.json with admin but no API URL evidence -> exit 1.
#
# Requires: docker, curl, python3.
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="${SCRIPT_DIR}/.."

# Gate: $1 = ZAP JSON report, $2 = exported URL list.
# Fails closed on an unparsable/empty report, a High alert, or no evidence that
# an authenticated /admin/ URL was visited.
gate()
{
    python3 - "$1" "$2" <<'PY'
import json
import sys

report_path, urls_path = sys.argv[1], sys.argv[2]
admin_marker = "/admin/"
api_marker   = "/api/v1/"


def as_list(value):
    if value is None:
        return []
    return value if isinstance(value, list) else [value]


try:
    with open(report_path, encoding="utf-8") as stream:
        report = json.load(stream)
except (OSError, json.JSONDecodeError) as error:
    print(f"FAIL: cannot read the ZAP report {report_path}: {error}", file=sys.stderr)
    sys.exit(1)

sites = as_list(report.get("site"))
if not sites:
    print("FAIL: the ZAP report has no site entries - the scan did not reach the target", file=sys.stderr)
    sys.exit(1)

counts = {}
high = []
for site in sites:
    for alert in as_list(site.get("alerts")):
        # Normalise: a numeric riskcode must not bypass the High gate.
        code = str(alert.get("riskcode"))
        counts[code] = counts.get(code, 0) + 1
        if code == "3":
            title = alert.get("alert") or alert.get("name") or "(unnamed)"
            instances = as_list(alert.get("instances"))
            if not instances:
                high.append(str(title))
            for instance in instances:
                high.append(f"{title} [{instance.get('method', '?')}] {instance.get('uri', '?')}")

names = {"3": "High", "2": "Medium", "1": "Low", "0": "Informational"}
for code in sorted(counts, reverse=True):
    print(f"{names.get(code, code)}: {counts[code]}")

if counts.get("3", 0):
    for entry in high:
        print(f"HIGH: {entry}", file=sys.stderr)
    print("FAIL: High-risk alerts found", file=sys.stderr)
    sys.exit(1)

try:
    with open(urls_path, encoding="utf-8", errors="replace") as stream:
        urls = stream.read()
except OSError:
    urls = ""

if admin_marker not in urls:
    print(f"FAIL: no authenticated admin URL ({admin_marker}) was reached", file=sys.stderr)
    sys.exit(1)

if api_marker not in urls:
    print(f"FAIL: no API URL ({api_marker}) was reached - the OpenAPI import did not run", file=sys.stderr)
    sys.exit(1)

print("PASS: authenticated admin and API surface reached, no High-risk alerts")
PY
}

if [[ "${1:-}" == "--self-test" ]]; then
    fixtures="${SCRIPT_DIR}/zap/fixtures"
    failures=0
    check()
    {
        local expected="$1" name="$2" report="$3" urls="$4" actual
        if gate "$report" "$urls" >/dev/null 2>&1; then
            actual=0
        else
            actual=$?
        fi
        if [[ "$actual" == "$expected" ]]; then
            echo "ok   ${name}: exit ${actual}"
        else
            echo "FAIL ${name}: expected exit ${expected}, got ${actual}" >&2
            failures=$((failures + 1))
        fi
    }
    check 1 high "${fixtures}/high.json" "${fixtures}/urls.txt"
    check 1 empty "${fixtures}/empty.json" "${fixtures}/urls.txt"
    check 0 medium "${fixtures}/medium.json" "${fixtures}/urls.txt"
    check 1 no-admin-evidence "${fixtures}/medium.json" /dev/null
    check 1 no-api-evidence "${fixtures}/medium.json" "${fixtures}/urls-admin-only.txt"
    if (( failures )); then
        echo "${failures} self-test(s) failed" >&2
        exit 1
    fi
    echo "all self-tests passed"
    exit 0
fi

IMAGE="${1:?usage: zap-scan.sh <image> [report-dir] (or --self-test)}"
REPORT_DIR="${2:-${REPO_ROOT}/out/zap}"

WORK="$(mktemp -d)"
NAME="pinghq-zap-target-$$"
ZAP_NAME="pinghq-zap-$$"
NETWORK="pinghq-zap-net-$$"
HOST_PORT=18080
TARGET_URL="http://127.0.0.1:${HOST_PORT}"
JAR="${WORK}/cookies.txt"
# Hex only: it can never contain the forbidden substrings "admin"/"pinghq".
NEW_PASSWORD="$(head -c 24 /dev/urandom | od -An -tx1 | tr -d ' \n')"

cleanup()
{
    exit_code=$?
    if (( exit_code != 0 )); then
        # Tag the target's log lines so CI can filter them from the real error.
        docker logs "$NAME" 2>&1 | sed 's/^/[app] /' >&2 || true
        # Best effort: keep the reports even when the run failed.
        if [[ -d "${WORK}/reports" ]]; then
            cp "${WORK}"/reports/* "$REPORT_DIR"/ 2>/dev/null || true
        fi
        if [[ -f "${WORK}/reports/zap-report.json" ]]; then
            echo "ZAP report: ${WORK}/reports/zap-report.json" >&2
        fi
    fi
    docker rm -f "$ZAP_NAME" "$NAME" >/dev/null 2>&1 || true
    docker network rm "$NETWORK" >/dev/null 2>&1 || true
    rm -rf "$WORK"
    exit "$exit_code"
}
trap cleanup EXIT

mkdir -p "${WORK}/data" "${WORK}/reports" "$REPORT_DIR"
chmod -R a+rwX "$WORK"

cat > "${WORK}/data/config.json" <<JSON
{
  "data_dir": "/data",
  "web": { "enabled": true, "bind": "0.0.0.0", "port": 8080 },
  "status_json_path": "/data/status.json",
  "status_html_path": "/data/status.html",
  "services": [
    {
      "id": "zap-http",
      "name": "ZAP HTTP",
      "type": "http",
      "target": "http://127.0.0.1:8080/api/status",
      "interval": 5
    }
  ]
}
JSON

docker network create "$NETWORK" >/dev/null
docker run -d --name "$NAME" --network "$NETWORK" \
    -p "127.0.0.1:${HOST_PORT}:8080" \
    -v "${WORK}/data:/data" \
    "$IMAGE" /data/config.json >/dev/null

# Wait for the image's own healthcheck (bounded).
for _ in {1..120}; do
    status="$(docker inspect --format '{{.State.Health.Status}}' "$NAME" 2>/dev/null || echo starting)"
    [[ "$status" == "healthy" ]] && break
    [[ "$status" == "unhealthy" ]] && { echo "target reported unhealthy" >&2; exit 1; }
    sleep 1
done
if [[ "$(docker inspect --format '{{.State.Health.Status}}' "$NAME")" != "healthy" ]]; then
    echo "timed out waiting for the target to become healthy" >&2
    exit 1
fi

csrf_of()
{
    sed -n 's/.*name="csrf" value="\([^"]*\)".*/\1/p' <<< "$1" | head -n1
}

login()
{
    local password="$1" page csrf
    page="$(curl -fsS -c "$JAR" -b "$JAR" "${TARGET_URL}/login")"
    csrf="$(csrf_of "$page")"
    [[ -n "$csrf" ]]
    curl -fsS -o /dev/null -c "$JAR" -b "$JAR" \
        --data-urlencode "username=admin" \
        --data-urlencode "password=${password}" \
        --data-urlencode "csrf=${csrf}" \
        "${TARGET_URL}/login"
}

# The bootstrap password is 0600 owned by UID 10001; read it inside the container.
BOOTSTRAP_PASSWORD="$(docker exec "$NAME" cat /data/initial_admin_password)"
login "$BOOTSTRAP_PASSWORD"

# A bootstrap admin must change the password first; the change drops all
# sessions, so log in again with the new one.
page="$(curl -fsS -c "$JAR" -b "$JAR" "${TARGET_URL}/admin/password")"
csrf="$(csrf_of "$page")"
[[ -n "$csrf" ]]
curl -fsS -o /dev/null -c "$JAR" -b "$JAR" \
    --data-urlencode "current_password=${BOOTSTRAP_PASSWORD}" \
    --data-urlencode "new_password=${NEW_PASSWORD}" \
    --data-urlencode "csrf=${csrf}" \
    "${TARGET_URL}/admin/password"
login "$NEW_PASSWORD"

SESSION="$(awk '$6 == "pinghq_session" {print $7}' "$JAR" | tail -n1)"
if [[ -z "$SESSION" ]]; then
    echo "no pinghq_session cookie after login" >&2
    exit 1
fi

sed -e "s/@TARGET@/${NAME}/g" -e "s/@SESSION@/${SESSION}/g" \
    "${SCRIPT_DIR}/zap/plan.yaml.template" > "${WORK}/plan.yaml"
cp "${REPO_ROOT}/docs/openapi.yaml" "${WORK}/openapi.yaml"
chmod a+r "${WORK}/openapi.yaml"

docker run --rm --name "$ZAP_NAME" --network "$NETWORK" \
    -v "${WORK}:/zap/wrk" \
    zaproxy/zap-stable zap.sh -cmd -autorun /zap/wrk/plan.yaml

cp "${WORK}"/reports/* "$REPORT_DIR"/
gate "${WORK}/reports/zap-report.json" "${WORK}/reports/urls.txt"
