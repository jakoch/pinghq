#!/usr/bin/env bash
# Build and run the libFuzzer targets from tests/fuzz.
#
# Each target runs against a working corpus under out/fuzz/corpus/<target>
# (seeded from the committed corpus on first use), so fuzzing never dirties
# the source tree. Crashes, timeouts and OOMs are written to out/fuzz/artifacts/.
#
# Usage:
#   ./build-tools/fuzz.sh [target] [seconds]
#
#   target   one of the fuzz_* targets (default: all of them)
#   seconds  fuzzing time per target (default: 30)
#
# Examples:
#   ./build-tools/fuzz.sh                          # build, then 30 s per target
#   ./build-tools/fuzz.sh fuzz_config 120          # one target for two minutes
#   NO_BUILD=1 JOBS=8 ./build-tools/fuzz.sh fuzz_id_token 600
#
# Environment:
#   PRESET     CMake preset (default: clang22-x64-linux-fuzz)
#   DURATION   fuzzing time per target when the argument is omitted (default: 30)
#   JOBS       parallel libFuzzer jobs, 0 = one process (default: 0)
#   NO_BUILD   set to 1 to skip configure/build
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "$ROOT"

PRESET="${PRESET:-clang22-x64-linux-fuzz}"
DURATION="${DURATION:-30}"
JOBS="${JOBS:-0}"
NO_BUILD="${NO_BUILD:-0}"

TARGETS=(fuzz_config fuzz_config_form fuzz_base64url fuzz_timestamp fuzz_id_token fuzz_cli)

case "${1:-}" in
  -h|--help)
    sed -n '2,27p' "$0"
    exit 0
    ;;
esac

selected="${1:-}"
if [[ -n "$selected" ]]; then
  case " ${TARGETS[*]} " in
    *" $selected "*) ;;
    *)
      echo "fuzz: unknown target '$selected' (choose: ${TARGETS[*]})" >&2
      exit 2
      ;;
  esac
fi
if [[ -n "${2:-}" ]]; then
  DURATION="$2"
fi
if ! [[ "$DURATION" =~ ^[0-9]+$ ]] || (( DURATION == 0 )); then
  echo "fuzz: seconds must be a positive integer, got '$DURATION'" >&2
  exit 2
fi

BINARY_DIR="$ROOT/out/build/$PRESET"
BIN_DIR="$BINARY_DIR/tests/fuzz"
WORK_DIR="$ROOT/out/fuzz"
ARTIFACT_DIR="$WORK_DIR/artifacts"

if [[ "$NO_BUILD" != "1" ]]; then
  cmake --preset "$PRESET"
  cmake --build "$BINARY_DIR" --target "${TARGETS[@]}"
fi

run_targets=("${TARGETS[@]}")
if [[ -n "$selected" ]]; then
  run_targets=("$selected")
fi

mkdir -p "$ARTIFACT_DIR"

for target in "${run_targets[@]}"; do
  binary="$BIN_DIR/$target"
  if [[ ! -x "$binary" ]]; then
    echo "fuzz: $binary not found; build it first (cmake --build --preset $PRESET)" >&2
    exit 2
  fi

  corpus="$WORK_DIR/corpus/$target"
  mkdir -p "$corpus"
  if [[ -z "$(ls -A "$corpus")" && -d "$ROOT/tests/fuzz/corpus/$target" ]]; then
    cp "$ROOT/tests/fuzz/corpus/$target/"* "$corpus/"
  fi

  args=("$corpus"
        "-max_total_time=$DURATION"
        "-artifact_prefix=$ARTIFACT_DIR/"
        "-print_final_stats=1")
  case "$target" in
    fuzz_config)      args+=("-dict=$ROOT/tests/fuzz/dictionaries/config.dict") ;;
    fuzz_config_form) args+=("-dict=$ROOT/tests/fuzz/dictionaries/config_form.dict") ;;
    fuzz_id_token)    args+=("-dict=$ROOT/tests/fuzz/dictionaries/id_token.dict") ;;
  esac
  if (( JOBS > 0 )); then
    args+=("-jobs=$JOBS" "-workers=$JOBS")
  fi

  echo "=== $target (${DURATION}s)"
  "$binary" "${args[@]}"
done

echo "fuzz: corpus and artifacts under $WORK_DIR"
