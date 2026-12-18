#!/usr/bin/env bash
# Regenerates docs/openapi.json from docs/openapi.yaml.
#
# The C++ test binary has no YAML parser, so tests/unit/test_api_contract.cpp
# validates the REST responses against the JSON copy instead. The copy records
# the SHA-256 of the YAML it was generated from in "x-source-sha256", and the
# test fails when the YAML changed without regenerating the JSON.
#
# Usage:
#   ./build-tools/openapi-json.sh
#   ./build-tools/openapi-json.sh --check   # fail if docs/openapi.json is stale
#
# Requires: python3 with PyYAML (the QA workflow runs --check).

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/.." && pwd)"

SOURCE="${REPO_ROOT}/docs/openapi.yaml"
TARGET="${REPO_ROOT}/docs/openapi.json"

check_only=false
if [[ "${1:-}" == "--check" ]]; then
  check_only=true
elif [[ $# -gt 0 ]]; then
  echo "Usage: $0 [--check]" >&2
  exit 2
fi

if [[ ! -f "${SOURCE}" ]]; then
  echo "Error: ${SOURCE} does not exist." >&2
  exit 1
fi

python3 - "${SOURCE}" "${TARGET}" "${check_only}" <<'PY'
import hashlib
import json
import sys

try:
    import yaml
except ImportError:
    sys.exit("PyYAML is required: pip install pyyaml (or apt install python3-yaml)")

source_path, target_path, check_only = sys.argv[1], sys.argv[2], sys.argv[3] == "true"

with open(source_path, "rb") as stream:
    raw = stream.read()

document = yaml.safe_load(raw)
# Pinned first so the provenance is visible at the top of the file.
document = {"x-source-sha256": hashlib.sha256(raw).hexdigest(), **document}
rendered = json.dumps(document, indent=2, ensure_ascii=False) + "\n"

try:
    with open(target_path, encoding="utf-8") as stream:
        current = stream.read()
except FileNotFoundError:
    current = None

if check_only:
    if current != rendered:
        print(f"{target_path} is stale; run build-tools/openapi-json.sh", file=sys.stderr)
        sys.exit(1)
    sys.exit(0)

if current == rendered:
    print(f"{target_path} is up to date")
    sys.exit(0)

with open(target_path, "w", encoding="utf-8", newline="\n") as stream:
    stream.write(rendered)
print(f"wrote {target_path}")
PY
