#!/usr/bin/env bash
# Merge fuzz inputs discovered under out/fuzz/corpus into the committed seed
# corpus in tests/fuzz/corpus, keeping only inputs that add coverage.
#
# Run build-tools/fuzz.sh first (locally or via CI artifact/cache) so there is
# something to merge. The merge is coverage-minimizing: libFuzzer copies only
# inputs that are not already covered by the destination corpus.
#
# Usage:
#   ./build-tools/fuzz-merge.sh [target...]
#
#   target   one of the fuzz_* targets (default: all of them)
#
# Environment:
#   PRESET     CMake preset (default: clang22-x64-linux-fuzz)
#   NO_BUILD   set to 1 to skip building the fuzz targets
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "$ROOT"

PRESET="${PRESET:-clang22-x64-linux-fuzz}"
NO_BUILD="${NO_BUILD:-0}"
TARGETS=(fuzz_config fuzz_config_form fuzz_base64url fuzz_timestamp fuzz_id_token fuzz_cli)

case "${1:-}" in
  -h|--help)
    sed -n '2,20p' "$0"
    exit 0
    ;;
esac

selected=()
for arg in "$@"; do
  case " ${TARGETS[*]} " in
    *" $arg "*) selected+=("$arg") ;;
    *)
      echo "fuzz-merge: unknown target '$arg' (choose: ${TARGETS[*]})" >&2
      exit 2
      ;;
  esac
done
if (( ${#selected[@]} == 0 )); then
  selected=("${TARGETS[@]}")
fi

if [[ "$NO_BUILD" != "1" ]]; then
  cmake --preset "$PRESET"
  cmake --build "$ROOT/out/build/$PRESET" --target "${selected[@]}"
fi

BIN_DIR="$ROOT/out/build/$PRESET/tests/fuzz"
for target in "${selected[@]}"; do
  binary="$BIN_DIR/$target"
  working="$ROOT/out/fuzz/corpus/$target"
  committed="$ROOT/tests/fuzz/corpus/$target"

  if [[ ! -x "$binary" ]]; then
    echo "fuzz-merge: $binary not found; build it first (cmake --build --preset $PRESET)" >&2
    exit 2
  fi
  if [[ ! -d "$working" ]]; then
    echo "fuzz-merge: no working corpus for $target; run build-tools/fuzz.sh first" >&2
    continue
  fi

  mkdir -p "$committed"
  before="$(find "$committed" -type f | wc -l)"
  "$binary" -merge=1 "$committed" "$working"
  after="$(find "$committed" -type f | wc -l)"
  echo "fuzz-merge: $target: $before -> $after inputs"
done
