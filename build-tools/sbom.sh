#!/usr/bin/env bash
# -----------------------------------------------------------------------------
# sbom.sh - emit a CycloneDX 1.5 SBOM of the vcpkg dependencies.
#
# Reads the installed vcpkg tree ($VCPKG_ROOT, default /opt/vcpkg) and prints a
# CycloneDX 1.5 JSON document to stdout, with the app version and vcpkg
# builtin-baseline taken from vcpkg.json. Regenerate it after dependency
# changes. Requires jq.
#
# Usage:
#   ./build-tools/sbom.sh
#
# Examples:
#   ./build-tools/sbom.sh > sbom.cdx.json
# -----------------------------------------------------------------------------
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="${SCRIPT_DIR}/.."
cd "$REPO_ROOT"

VCPKG_ROOT="${VCPKG_ROOT:-/opt/vcpkg}"
VCPKG="${VCPKG_ROOT}/vcpkg"
if [[ ! -x "$VCPKG" ]]; then
    echo "error: vcpkg not found at $VCPKG (set VCPKG_ROOT)" >&2
    exit 1
fi
if ! command -v jq >/dev/null 2>&1; then
    echo "error: jq is required" >&2
    exit 1
fi

BASELINE="$(jq -r '.["builtin-baseline"] // ""' vcpkg.json)"
APP_VERSION="$(jq -r '.version // ""' vcpkg.json)"

"$VCPKG" list --x-json | jq --arg baseline "$BASELINE" --arg app_version "$APP_VERSION" '
{
  bomFormat: "CycloneDX",
  specVersion: "1.5",
  version: 1,
  metadata: {
    component: { type: "application", name: "pinghq", version: $app_version },
    properties: [ { name: "vcpkg:builtin-baseline", value: $baseline } ]
  },
  components: [
    to_entries[] | .value |
    {
      type: "library",
      name: .package_name,
      version: (.version + (if .port_version > 0 then "#" + (.port_version | tostring) else "" end)),
      "bom-ref": ("pkg:vcpkg/" + .package_name + "@" + .version + "?triplet=" + .triplet),
      properties: [ { name: "vcpkg:triplet", value: .triplet } ]
    }
  ] | sort_by(.name)
}'
