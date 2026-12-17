#!/usr/bin/env bash
# run-scale.sh - eco-test's scale measurements (plans/eco-0.3.0-elm-explorations-12-eco-test-compat-scale-backends.md,
# Design 3). Run by hand, once per configuration, on an idle machine; the numbers go in the plan's "Measurements"
# section with the machine named (this script prints its description first).
#
#   eco-test/tests/scale/run-scale.sh [--build DIR] [--compiler ECO] [--target native|jvm|js] [--workers N]
#                                     [--work DIR] [--configs "indexed:1000000 plain:1000000 ..."] [--no-extras]
#
# For each configuration (default: indexed 10^6, 10^7, 10^8 and plain 10^6) it writes a project with gen.py, builds
# the runner (`eco-test make`, timed apart), then runs it with `--workers N` (default: the logical cores),
# `--report console`, under GNU time, and prints one table row: the supervisor's wall time (summary.json wallMs)
# and tests/s, the supervisor's peak RSS (summary.json supervisorPeakRssKb, getrusage(RUSAGE_SELF)), the largest
# single worker's peak RSS (workersPeakRssKb, from that worker's wait4 rusage), GNU time's "Maximum resident set
# size" of the whole command (the largest of eco-test and every child it waited for, the eco compiler runs
# included: a cross-check only), the results count (which the supervisor checks against its bitmap) and the exit
# code. `--keep-results` is passed so that summary.json can be read; the results directory is removed after.
#
# The extras (unless --no-extras), on the plain project of the largest plain configuration:
#   - the `--exposed-types` query alone, on a fresh build directory (the second front-end pass of plan 09);
#   - one worker building the plain suite's runner list (`fromTest`) and running one test (`--only-id 0`):
#     its wall time and peak RSS (plan 10's risk: each worker holds its own copy of the list, ruling M3).
# The supervisor alone at 10^8 tests (the fake worker) is a unit test:
#   ECO_TEST_SCALE=1 build/eco-test/eco-test-unit "scale:"
#
# Pass bars (C5): indexed worker peak RSS at 10^8 within 10 % of 10^6; the 10^8 run finishes with exit 0 and
# 10^8 results; supervisor peak RSS under 64 MB at every size. The script prints whether each holds.
set -euo pipefail
here="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
root="$(cd "$here/../../.." && pwd)"
build="$root/build"
compiler=""
target="native"
workers="$(nproc)"
work="/tmp/eco-test-scale"
configs="indexed:1000000 indexed:10000000 indexed:100000000 plain:1000000"
extras=1
while [[ $# -gt 0 ]]; do
    case "$1" in
        --build) build="$2"; shift 2 ;;
        --compiler) compiler="$2"; shift 2 ;;
        --target) target="$2"; shift 2 ;;
        --workers) workers="$2"; shift 2 ;;
        --work) work="$2"; shift 2 ;;
        --configs) configs="$2"; shift 2 ;;
        --no-extras) extras=0; shift ;;
        *) echo "run-scale.sh: unknown argument $1" >&2; exit 1 ;;
    esac
done
compiler="${compiler:-$build/compiler/build-kernel/bin/eco}"
eco_test="$build/eco-test/eco-test"
gnu_time=/usr/bin/time
mkdir -p "$work"

field() {  # field FILE KEY: a top-level field of a JSON file, or "-"
    python3 -c 'import json,sys
try:
    print(json.load(open(sys.argv[1])).get(sys.argv[2], "-"))
except Exception:
    print("-")' "$1" "$2"
}
max_rss() {  # GNU time's maximum resident set size (KiB) in FILE
    sed -n 's/^[[:space:]]*Maximum resident set size (kbytes): //p' "$1"
}
elapsed() {  # GNU time's wall clock in FILE, as written ("m:ss.cc" or "h:mm:ss")
    sed -n 's/^[[:space:]]*Elapsed (wall clock) time (h:mm:ss or m:ss): //p' "$1"
}

echo "## Machine"
echo
echo "| | |"
echo "|---|---|"
echo "| CPU | $(lscpu | sed -n 's/^Model name:[[:space:]]*//p' | head -1) |"
echo "| logical cores | $(nproc) |"
echo "| RAM | $(free -g | awk '/^Mem:/ {print $2 " GiB"}') |"
echo "| kernel | $(uname -sr) |"
if [[ -f /.dockerenv ]] || grep -qE '(docker|containerd|kubepods|lxc)' /proc/1/cgroup 2>/dev/null; then
    echo "| environment | container |"
else
    echo "| environment | host (no container detected) |"
fi
echo "| build | $build ($(sed -n 's/^CMAKE_BUILD_TYPE:STRING=//p' "$build/CMakeCache.txt")) |"
echo "| target, workers | $target, $workers |"
echo
echo "| configuration | tests | build s | wall s | tests/s | supervisor peak RSS KB | largest worker peak RSS KB | GNU time max RSS KB | results | exit |"
echo "|---|---|---|---|---|---|---|---|---|---|"

declare -A worker_peak sup_peak exit_of results_of
for cfg in $configs; do
    kind="${cfg%%:*}"
    n="${cfg##*:}"
    proj="$work/$kind-$n"
    python3 "$here/gen.py" "$proj" "--$kind" "$n"
    common=(--compiler "$compiler" --target "$target")
    t0=$(date +%s.%N)
    if ! (cd "$proj" && "$eco_test" make "${common[@]}" > "$proj/make.out" 2>&1); then
        echo "run-scale.sh: the build of $cfg failed:" >&2
        cat "$proj/make.out" >&2
        exit 1
    fi
    t1=$(date +%s.%N)
    build_s=$(python3 -c "print(f'{$t1 - $t0:.1f}')")
    results="$proj/results"
    rm -rf "$results"
    set +e
    (cd "$proj" && "$gnu_time" -v -o "$proj/time.txt" "$eco_test" "${common[@]}" --workers "$workers" \
        --report console --keep-results --results-dir "$results" > "$proj/run.out" 2> "$proj/run.err")
    code=$?
    set -e
    summary="$results/summary.json"
    wall_ms=$(field "$summary" wallMs)
    count=$(field "$summary" results)
    sp=$(field "$summary" supervisorPeakRssKb)
    wp=$(field "$summary" workersPeakRssKb)
    rate=$(python3 -c "w=float('$wall_ms') if '$wall_ms' != '-' else 0; c=float('$count') if '$count' != '-' else 0; print(f'{c / (w / 1000):,.0f}' if w else '-')")
    wall_s=$(python3 -c "print(f'{float(\"$wall_ms\") / 1000:.2f}' if '$wall_ms' != '-' else '-')")
    echo "| $kind $n | $n | $build_s | $wall_s | $rate | $sp | $wp | $(max_rss "$proj/time.txt") | $count | $code |"
    worker_peak[$cfg]=$wp
    sup_peak[$cfg]=$sp
    exit_of[$cfg]=$code
    results_of[$cfg]=$count
    rm -rf "$results"
done
echo

if [[ $extras -eq 1 ]]; then
    plain_cfg=""
    for cfg in $configs; do [[ "$cfg" == plain:* ]] && plain_cfg="$cfg"; done
    if [[ -n "$plain_cfg" ]]; then
        n="${plain_cfg##*:}"
        proj="$work/plain-$n"
        gen="$proj/elm-stuff/eco-test"
        echo "### Extras on plain $n"
        echo
        # The query alone, on a fresh build directory: what eco-test's front end runs before the runner build.
        find "$gen" -maxdepth 3 -name scale-query-measure -exec rm -rf {} + 2>/dev/null || true
        rm -f "$work/query.json"
        (cd "$gen" && "$gnu_time" -v -o "$work/query-time.txt" "$compiler" make --output=/dev/null \
            --builddir=scale-query-measure --exposed-types="$work/query.json" \
            --local-package=eco/test="$root/eco-test/package" "$proj/tests/ScaleTests.elm" > "$work/query.out" 2>&1)
        echo "- \`--exposed-types\` query alone, fresh build directory: $(elapsed "$work/query-time.txt") wall," \
            "$(max_rss "$work/query-time.txt") KB peak RSS"
        # One worker: fromTest over the whole plain suite, then one test.
        results="$proj/results-one"
        rm -rf "$results"
        (cd "$proj" && "$eco_test" --compiler "$compiler" --target "$target" --workers 1 --only-id 0 \
            --report console --keep-results --results-dir "$results" > "$proj/one.out" 2>&1) || true
        echo "- one worker, \`--only-id 0\` (fromTest of the whole suite plus one test):" \
            "$(field "$results/summary.json" wallMs) ms supervisor wall," \
            "$(field "$results/summary.json" workersPeakRssKb) KB worker peak RSS"
        rm -rf "$results"
        echo
    fi
fi

echo "### Pass bars"
echo
small="indexed:1000000"
big="indexed:100000000"
if [[ -n "${worker_peak[$small]:-}" && -n "${worker_peak[$big]:-}" ]]; then
    python3 -c "a=float('${worker_peak[$small]}'); b=float('${worker_peak[$big]}'); r=(b-a)/a*100
print(f'- indexed worker peak RSS 10^8 vs 10^6: {b:.0f} vs {a:.0f} KB ({r:+.1f} %):', 'PASS' if abs(r) <= 10 else 'FAIL')"
fi
if [[ -n "${exit_of[$big]:-}" ]]; then
    if [[ "${exit_of[$big]}" == 0 && "${results_of[$big]}" == 100000000 ]]; then
        echo "- the 10^8 run: exit 0, 100000000 results: PASS"
    else
        echo "- the 10^8 run: exit ${exit_of[$big]}, ${results_of[$big]} results: FAIL"
    fi
fi
bar=PASS
for cfg in "${!sup_peak[@]}"; do
    v="${sup_peak[$cfg]}"
    if [[ "$v" == "-" || "$v" -ge 65536 ]]; then bar=FAIL; fi
done
echo "- supervisor peak RSS under 64 MB at every size: $bar"
