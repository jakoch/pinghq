#!/usr/bin/env bash
# Gates benchmark results against a checked-in baseline.
#
# Usage:
#   benchmark-gate.sh                 run the benchmarks and compare to the baseline
#   benchmark-gate.sh --update-baseline   run the benchmarks and rewrite the baseline
#   benchmark-gate.sh --compare <baseline.json> <current.json>
#   benchmark-gate.sh --self-test
#
# The baseline is {"<benchmark name>": <mean in ns>, ...}. A --compare input may
# be that same shape or a Catch2 JSON report ({"benchmarks":[{name, metrics}]}),
# which is what the CI run produces.
#
# Fails when a benchmark is slower than its baseline by more than
# THRESHOLD_PERCENT. Hosted runners are noisy, hence the generous default.
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="${SCRIPT_DIR}/.."
BASELINE="${REPO_ROOT}/benchmark-baseline.json"
PRESET="clang22-x64-linux-dbg-cov"
BINARY_DIR="${REPO_ROOT}/out/build/${PRESET}"
THRESHOLD_PERCENT=20

# The benchmark report is scratch; never leave it behind on a failed compare.
REPORT=""
trap '[[ -n "$REPORT" ]] && rm -f "$REPORT"' EXIT

# Compares two files; prints a table and exits 1 on a regression.
compare()
{
    python3 - "$1" "$2" "$THRESHOLD_PERCENT" <<'PY'
import json
import sys


def load_means(path):
    with open(path, encoding="utf-8") as stream:
        document = json.load(stream)
    if "benchmarks" in document:
        means = {}
        for bench in document["benchmarks"]:
            for metric in bench.get("metrics", []):
                if metric.get("name") == "mean":
                    means[bench["name"]] = float(metric["value"])
        return means
    return {name: float(value) for name, value in document.items()}


baseline_path, current_path, threshold = sys.argv[1], sys.argv[2], float(sys.argv[3])
baseline = load_means(baseline_path)
current = load_means(current_path)

print(f"{'benchmark':<50} {'baseline':>12} {'current':>12} {'delta':>9}")
regressions = []
for name in sorted(current):
    value = current[name]
    if name not in baseline:
        print(f"{name:<50} {'-':>12} {value:>12.1f} {'new':>9}")
        continue
    base = baseline[name]
    delta = (value - base) * 100.0 / base if base else 0.0
    print(f"{name:<50} {base:>12.1f} {value:>12.1f} {delta:>8.1f}%")
    if delta > threshold:
        regressions.append((name, base, value, delta))

for name in sorted(set(baseline) - set(current)):
    print(f"{name:<50} {baseline[name]:>12.1f} {'-':>12} {'missing':>9}")

if regressions:
    for name, base, value, delta in regressions:
        print(f"REGRESSION: {name} {base:.1f} -> {value:.1f} ns ({delta:.1f}% > {threshold:.0f}%)", file=sys.stderr)
    sys.exit(1)
print("no benchmark regressed beyond the threshold")
PY
}

self_test()
{
    local fixtures="${SCRIPT_DIR}/benchmark-fixtures"
    local failures=0
    run_case()
    {
        local expected="$1" name="$2" current="$3" actual
        if compare "${fixtures}/baseline.json" "$current" >/dev/null 2>&1; then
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
    run_case 0 within-threshold "${fixtures}/current-ok.json"
    run_case 1 regressed "${fixtures}/current-regressed.json"
    run_case 0 missing-benchmark "${fixtures}/current-missing.json"
    run_case 0 new-benchmark "${fixtures}/current-new.json"
    (( failures == 0 )) || exit 1
    echo "all self-tests passed"
}

run_benchmarks()
{
    local report="$1"
    cmake --build "${BINARY_DIR}" --target benchmarks -j"$(nproc)"
    "${BINARY_DIR}/benchmarks" --reporter json --out "${report}"
}

write_baseline()
{
    local report="$1"
    python3 - "${report}" "${BASELINE}" <<'PY'
import json
import sys

with open(sys.argv[1], encoding="utf-8") as stream:
    document = json.load(stream)
means = {}
for bench in document.get("benchmarks", []):
    for metric in bench.get("metrics", []):
        if metric.get("name") == "mean":
            means[bench["name"]] = round(float(metric["value"]), 2)
if not means:
    print("no benchmarks found in the report; baseline not written", file=sys.stderr)
    sys.exit(1)
with open(sys.argv[2], "w", encoding="utf-8") as stream:
    json.dump(dict(sorted(means.items())), stream, indent=2)
    stream.write("\n")
print(f"baseline written: {len(means)} benchmarks")
PY
}

case "${1:-}" in
    --compare)
        compare "$2" "$3"
        ;;
    --self-test)
        self_test
        ;;
    --update-baseline)
        # A baseline update is a deliberate local action, never an automated one.
        if [[ -n "${CI:-}" ]]; then
            echo "refusing to update the baseline in CI; run it locally on a dedicated branch" >&2
            exit 2
        fi
        REPORT="$(mktemp)"
        run_benchmarks "$REPORT"
        write_baseline "$REPORT"
        ;;
    *)
        REPORT="$(mktemp)"
        run_benchmarks "$REPORT"
        compare "$BASELINE" "$REPORT"
        ;;
esac
