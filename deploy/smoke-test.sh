#!/usr/bin/env bash
# Smoke-tests a built pinghq image: start it, wait for the Docker healthcheck,
# probe it with --healthcheck and wait for an ICMP service to report up.
set -euo pipefail

IMAGE="${1:?usage: smoke-test.sh <image>}"
NAME="pinghq-smoke-$$"
WORK="$(mktemp -d)"
STATUS_JSON="${WORK}/data/status.json"

# exit_code is set at trap time; initialized so the assignment is explicit.
exit_code=0
trap 'exit_code=$?
if docker inspect "$NAME" >/dev/null 2>&1; then
    if [[ "$exit_code" -ne 0 ]]; then
        docker logs "$NAME" >&2 || true
    fi
    docker rm -f "$NAME" >/dev/null 2>&1 || true
fi
rm -rf "$WORK" || true' EXIT

mkdir -p "$WORK/data"
cat > "$WORK/data/config.json" <<JSON
{
  "data_dir": "/data",
  "web": { "enabled": true, "bind": "0.0.0.0", "port": 8080 },
  "status_json_path": "/data/status.json",
  "status_html_path": "/data/status.html",
  "services": [
    { "id": "smoke-icmp", "name": "Smoke ICMP", "type": "icmp", "target": "127.0.0.1", "interval": 1 }
  ]
}
JSON

# The image runs as UID 10001, so it must be able to traverse $WORK (mktemp
# creates it 0700 for the runner user) and write to the mounted /data.
chmod -R a+rwX "$WORK"

docker run -d --name "$NAME" \
    -v "${WORK}/data:/data" \
    --sysctl net.ipv4.ping_group_range="0 2147483647" \
    "$IMAGE" /data/config.json >/dev/null

# Docker's own HEALTHCHECK must report healthy (the binary's --healthcheck).
# start-period 10s + interval 30s + 3 retries can take ~70s for a slow start.
for _ in {1..120}; do
    status="$(docker inspect --format '{{.State.Health.Status}}' "$NAME" 2>/dev/null || echo starting)"
    [[ "$status" == "healthy" ]] && break
    [[ "$status" == "unhealthy" ]] && { echo "container reported unhealthy" >&2; exit 1; }
    sleep 1
done
if [[ "$status" != "healthy" ]]; then
    echo "timed out waiting for the container to become healthy" >&2
    docker inspect --format 'status={{.State.Status}} health={{.State.Health.Status}}' "$NAME" >&2 || true
    exit 1
fi

# And the binary answers directly (on PATH inside the image).
docker exec "$NAME" pinghq --healthcheck

# The ICMP check ran in-process: status.json must report the service up.
for _ in {1..30}; do
    if [[ -f "$STATUS_JSON" ]] &&
        grep -Eq '"id"[[:space:]]*:[[:space:]]*"smoke-icmp"' "$STATUS_JSON" &&
        grep -Eq '"status"[[:space:]]*:[[:space:]]*"up"' "$STATUS_JSON"; then
        exit 0
    fi
    sleep 1
done
echo "ICMP service did not report up; status.json:" >&2
cat "$STATUS_JSON" >&2 || true
exit 1
