#!/usr/bin/env bash
# -----------------------------------------------------------------------------
# release-tag.sh - propagate the release version and create a release tag.
#
# VERSION in this file is the single source of truth. Running the script
# updates VERSION in this script (when a new version is passed), the version
# field in vcpkg.json and PROJECT_NUMBER in doxygen.conf, commits those files,
# and creates an annotated v<VERSION> tag.
#
# Usage:
#   ./build-tools/release-tag.sh [--push] [VERSION]
#
# Examples:
#   ./build-tools/release-tag.sh 0.1.0
#   ./build-tools/release-tag.sh --push 0.1.0
#   ./build-tools/release-tag.sh          # sync/tag the current VERSION
# -----------------------------------------------------------------------------
set -euo pipefail

VERSION="0.1.0"
PUSH=false
NEW_VERSION=""

SCRIPT_PATH="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)/$(basename "${BASH_SOURCE[0]}")"
REPO_ROOT="$(cd "$(dirname "${SCRIPT_PATH}")/.." && pwd)"
VCPKG_JSON="${REPO_ROOT}/vcpkg.json"
DOXYGEN_CONF="${REPO_ROOT}/doxygen.conf"

usage() {
  cat <<'EOF'
Usage: ./build-tools/release-tag.sh [--push] [VERSION]

Updates VERSION in this script, vcpkg.json and doxygen.conf, commits the
version bump, and creates an annotated tag v<VERSION>.

Options:
  --push    Push the current branch and the new tag to origin.
  -h, --help
EOF
}

while [[ $# -gt 0 ]]; do
  case "$1" in
    --push)
      PUSH=true
      shift
      ;;
    -h|--help)
      usage
      exit 0
      ;;
    -*)
      echo "Error: unknown option '$1'." >&2
      usage >&2
      exit 2
      ;;
    *)
      if [[ -n "${NEW_VERSION}" ]]; then
        echo "Error: only one version may be supplied." >&2
        usage >&2
        exit 2
      fi
      NEW_VERSION="${1#v}"
      shift
      ;;
  esac
done

if [[ -n "${NEW_VERSION}" ]]; then
  VERSION="${NEW_VERSION}"
fi

if [[ ! "${VERSION}" =~ ^[0-9]+\.[0-9]+\.[0-9]+([-.][0-9A-Za-z.-]+)?$ ]]; then
  echo "Error: invalid version '${VERSION}'; expected semver like 1.2.3 or 1.2.3-rc.1." >&2
  exit 1
fi

for file in "${VCPKG_JSON}" "${DOXYGEN_CONF}"; do
  if [[ ! -f "${file}" ]]; then
    echo "Error: ${file} does not exist." >&2
    exit 1
  fi
done

if ! command -v jq >/dev/null 2>&1; then
  echo "Error: jq is required to update vcpkg.json." >&2
  exit 1
fi

if ! command -v git >/dev/null 2>&1; then
  echo "Error: git is required." >&2
  exit 1
fi

if ! git -C "${REPO_ROOT}" rev-parse --is-inside-work-tree >/dev/null 2>&1; then
  echo "Error: ${REPO_ROOT} is not a git repository." >&2
  exit 1
fi

TAG="v${VERSION}"
if git -C "${REPO_ROOT}" rev-parse -q --verify "refs/tags/${TAG}" >/dev/null; then
  echo "Error: tag ${TAG} already exists." >&2
  exit 1
fi

UNRELATED_STAGED="$(git -C "${REPO_ROOT}" diff --cached --name-only | \
  grep -Ev '^(vcpkg\.json|doxygen\.conf|build-tools/release-tag\.sh)$' || true)"
if [[ -n "${UNRELATED_STAGED}" ]]; then
  echo "Error: unrelated staged changes present; commit or unstage them first:" >&2
  echo "${UNRELATED_STAGED}" >&2
  exit 1
fi

TMP_FILE="$(mktemp)"
cleanup() { rm -f "${TMP_FILE}"; }
trap cleanup EXIT

# Update VERSION in this script when a new version was passed on the CLI.
if [[ -n "${NEW_VERSION}" ]]; then
  sed -E "s/^VERSION=\"[^\"]+\"$/VERSION=\"${VERSION}\"/" "${SCRIPT_PATH}" > "${TMP_FILE}"
  if ! grep -q "^VERSION=\"${VERSION}\"$" "${TMP_FILE}"; then
    echo "Error: could not update VERSION in ${SCRIPT_PATH}." >&2
    exit 1
  fi
  cat "${TMP_FILE}" > "${SCRIPT_PATH}"
fi

# Update the vcpkg manifest version.
jq --arg version "${VERSION}" '.version = $version' "${VCPKG_JSON}" > "${TMP_FILE}"
if ! jq -e --arg version "${VERSION}" '.version == $version' "${TMP_FILE}" >/dev/null; then
  echo "Error: failed to update version in ${VCPKG_JSON}." >&2
  exit 1
fi
cat "${TMP_FILE}" > "${VCPKG_JSON}"

# Update the Doxygen project number.
sed -E "s/^(PROJECT_NUMBER[[:space:]]*=[[:space:]]*).*/\1${VERSION}/" \
  "${DOXYGEN_CONF}" > "${TMP_FILE}"
PROJECT_NUMBER="$(sed -nE 's/^PROJECT_NUMBER[[:space:]]*=[[:space:]]*(.*)$/\1/p' "${TMP_FILE}")"
if [[ "${PROJECT_NUMBER}" != "${VERSION}" ]]; then
  echo "Error: failed to update PROJECT_NUMBER in ${DOXYGEN_CONF}." >&2
  exit 1
fi
cat "${TMP_FILE}" > "${DOXYGEN_CONF}"

git -C "${REPO_ROOT}" add -- vcpkg.json doxygen.conf build-tools/release-tag.sh
if ! git -C "${REPO_ROOT}" diff --cached --quiet -- \
  vcpkg.json doxygen.conf build-tools/release-tag.sh; then
  git -C "${REPO_ROOT}" commit -m "chore: release ${TAG}"
fi

git -C "${REPO_ROOT}" tag -a "${TAG}" -m "Release ${TAG}"

if [[ "${PUSH}" == true ]]; then
  BRANCH="$(git -C "${REPO_ROOT}" symbolic-ref --short HEAD)"
  git -C "${REPO_ROOT}" push origin "${BRANCH}" "refs/tags/${TAG}"
fi

echo "Released ${TAG}"
