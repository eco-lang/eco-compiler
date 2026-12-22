#!/bin/sh
# Negative controls of the eco-run gate (plans/eco-run-jit-10-parity-gate.md, Design 8): a broken
# eco-run must make the gate fail, and a lowering failure after the guest started must be told
# apart from a program that exits 125. No hook in eco-run: the runner cases replace the binary
# through ECO_RUN with a wrapper (eco-run-*.sh beside this script), which runs the real binary from
# ECO_RUN_E2E_REAL. The direct cases run eco-run on the lazy engine's failure fixtures.
#
#   usage: check-eco-run-controls.sh <runner> <eco-run> <repo-root> [--spec-cases] -- <runner mode args>
#
# The mode arguments are the gate target's (`--engine=eco-run --mlir-from=jit` in the quick leg,
# `--engine=eco-run` in Gate B2). --spec-cases adds the two cases of 06's speculation fixtures.
set -u

RUNNER=${1:?usage: check-eco-run-controls.sh <runner> <eco-run> <repo-root> [--spec-cases] -- <mode args>}
ECORUN=${2:?usage: check-eco-run-controls.sh <runner> <eco-run> <repo-root> [--spec-cases] -- <mode args>}
ROOT=${3:?usage: check-eco-run-controls.sh <runner> <eco-run> <repo-root> [--spec-cases] -- <mode args>}
shift 3
SPEC=0
while [ $# -gt 0 ] && [ "$1" != "--" ]; do
    case "$1" in
        --spec-cases) SPEC=1 ;;
        *) echo "check-eco-run-controls.sh: unknown option '$1'" >&2; exit 2 ;;
    esac
    shift
done
[ "${1:-}" = "--" ] && shift
# What remains in "$@" are the runner's mode arguments.

S="$ROOT/test/scripts"
LATE_FIXTURE="$ROOT/test/codegen/jit_lazy_late_failure.mlir"
SPEC_CALLED="$ROOT/test/codegen/jit_spec_failure_called.mlir"
SPEC_UNCALLED="$ROOT/test/codegen/jit_spec_failure_uncalled.mlir"
# Read from test/codegen/jit_lazy_late_failure.mlir: the function with the invalid inline assembly,
# and the line its main prints (on stderr, through eco.dbg) before the call.
LATE_FN=broken
LATE_OUT='[eco.dbg] 1'
# Read from test/codegen/jit_spec_failure_called.mlir and jit_spec_failure_uncalled.mlir: the
# function whose unit fails in the backend.
SPEC_FN=bad
T=$(mktemp -d "${TMPDIR:-/tmp}/eco-run-controls.XXXXXX") || exit 2
trap 'rm -rf "$T"' EXIT
ulimit -c 0

# M33c: eager is forced off Linux x86-64, where a late failure is a start-up failure.
LAZY=1
if [ "$(uname -s)" != Linux ] || [ "$(uname -m)" != x86_64 ]; then LAZY=0; fi

failed=0
pass() { echo "PASS eco-run-control/$1"; }
skip() { echo "SKIP eco-run-control/$1: eager forced on this platform"; }
fail() {
    echo "FAIL eco-run-control/$1: $2"
    [ -n "${3:-}" ] && [ -f "$3" ] && head -n 5 "$3" | sed 's/^/    /'
    failed=$((failed + 1))
}

# runner_case <name> <wrapper|-> <test> <PASS|FAIL> <reason text|-> <runner mode args...>
# Runs the runner on one test with ECO_RUN set to the wrapper (unset for `-`: the real eco-run given
# by --eco-run) and checks its exit status, the verdict line and the reason text.
runner_case() {
    name=$1; wrapper=$2; test=$3; want=$4; reason=$5
    shift 5
    out="$T/$name.out"
    if [ "$wrapper" = - ]; then
        env -u ECO_RUN ECO_RUN_E2E_TAG="control-$name" \
            "$RUNNER" --eco-run="$ECORUN" "$@" --filter "$test" > "$out" 2>&1
    else
        env ECO_RUN="$S/$wrapper" ECO_RUN_E2E_REAL="$ECORUN" ECO_RUN_E2E_TAG="control-$name" \
            "$RUNNER" --eco-run="$ECORUN" "$@" --filter "$test" > "$out" 2>&1
    fi
    st=$?
    if [ "$want" = PASS ]; then
        if [ "$st" -eq 0 ] && grep -q "^PASS  $test" "$out"; then pass "$name"; else
            fail "$name" "runner exit $st, expected 0 and PASS  $test" "$out"; fi
        return
    fi
    if [ "$st" -ne 1 ]; then fail "$name" "runner exit $st, expected 1" "$out"; return; fi
    line=$(grep "^FAIL  $test" "$out" | head -n 1)
    if [ -z "$line" ]; then fail "$name" "no FAIL line for $test" "$out"; return; fi
    case "$line" in
        *"$reason"*) pass "$name" ;;
        *) fail "$name" "the reason lacks '$reason': $line" ;;
    esac
}

# The mode arguments, then the variables a mode leg sets, are kept for the first three cases; the
# late-failure case removes them, so a mode leg cannot turn the late failure into a start-up failure.
# The CHECK oracle reports a CHECK line it does not find as "Missing pattern: <line>".
runner_case garble eco-run-garble.sh eco-divergence/DeepRecursion64MiBStackTest FAIL "Missing pattern" "$@"
runner_case status0 eco-run-status0.sh eco-system/HarnessExitNonZeroTest FAIL exit "$@"
runner_case noready eco-run-noready.sh eco-divergence/DeepRecursion64MiBStackTest FAIL "start-up failure" "$@"
if [ "$LAZY" = 1 ]; then
    ( unset ECO_RUN_EXTRA_FLAGS ECO_JIT_EAGER ECO_RUN_SPECULATE
      failed=0
      runner_case late-failure eco-run-late-failure.sh eco-system/ExitCode125Test FAIL "after the guest started" "$@"
      exit "$failed" ) || failed=$((failed + 1))
else
    skip late-failure
fi
# The control of the controls: the real eco-run passes the same tests (one filtered run each, so no
# run replaces a corpus run's results-last.tsv).
before=$failed
for t in eco-divergence/DeepRecursion64MiBStackTest eco-system/HarnessExitNonZeroTest eco-system/ExitCode125Test; do
    runner_case real - "$t" PASS - "$@" > "$T/real.txt"
    grep -v '^PASS ' "$T/real.txt" || true
done
[ "$failed" -eq "$before" ] && pass real

# The direct cases: eco-run alone, -O2, with the mode settings removed.
direct() {  # direct <ready file> <eco-run args...>: runs eco-run, status in $st
    rf=$1; shift
    rm -f "$rf"
    st=0
    env -u ECO_RUN_EXTRA_FLAGS -u ECO_JIT_EAGER -u ECO_RUN_SPECULATE \
        "$ECORUN" -O2 --ready-file="$rf" "$@" > "$T/d.out" 2> "$T/d.err" < /dev/null || st=$?
}
# one_line <fn>: stderr has exactly one line starting `eco-run: `, and it names <fn>.
one_line() {
    [ "$(grep -c '^eco-run: ' "$T/d.err")" -eq 1 ] && grep -q "^eco-run: cannot lower or link $1: " "$T/d.err"
}

if [ "$LAZY" = 1 ]; then
    direct "$T/late.ready" "$LATE_FIXTURE"
    if [ "$st" -eq 125 ] && [ "$(cat "$T/late.ready" 2>/dev/null)" = failed ] \
       && [ "$(wc -c < "$T/late.ready")" -eq 7 ] && grep -qxF "$LATE_OUT" "$T/d.err" && one_line "$LATE_FN"; then
        pass late-direct-lazy
    else
        fail late-direct-lazy "status $st (want 125), ready file '$(cat "$T/late.ready" 2>/dev/null || echo absent)' (want failed), stderr:" "$T/d.err"
    fi
else
    skip late-direct-lazy
fi
direct "$T/late-eager.ready" --eager "$LATE_FIXTURE"
if [ "$st" -eq 125 ] && [ ! -e "$T/late-eager.ready" ] && grep '^eco-run: ' "$T/d.err" | grep -q "$LATE_FN"; then
    pass late-direct-eager
else
    fail late-direct-eager "status $st (want 125), ready file $([ -e "$T/late-eager.ready" ] && echo present || echo absent) (want absent), stderr:" "$T/d.err"
fi

if [ "$SPEC" = 1 ]; then
    if [ "$LAZY" = 1 ]; then
        direct "$T/spec.ready" --speculate=plan --jit-threads=4 "$SPEC_CALLED"
        if [ "$st" -eq 125 ] && [ "$(cat "$T/spec.ready" 2>/dev/null)" = failed ] && one_line "$SPEC_FN" \
           && [ "$(wc -l < "$T/d.err")" -eq 1 ]; then
            pass spec-called
        else
            fail spec-called "status $st (want 125), ready file '$(cat "$T/spec.ready" 2>/dev/null || echo absent)', stderr:" "$T/d.err"
        fi
        ok=1; seen=""
        direct "$T/u1.ready" --speculate=off "$SPEC_UNCALLED"
        cp "$T/d.out" "$T/u1.out"
        { [ "$st" -eq 0 ] && [ "$(cat "$T/u1.ready" 2>/dev/null)" = ready ] && ! grep -q '^eco-run: ' "$T/d.err"; } \
            || { ok=0; seen="off: status $st, ready '$(cat "$T/u1.ready" 2>/dev/null || echo absent)'"; }
        direct "$T/u2.ready" --speculate=plan --jit-threads=4 "$SPEC_UNCALLED"
        { [ "$st" -eq 0 ] && [ "$(cat "$T/u2.ready" 2>/dev/null)" = ready ] && ! grep -q '^eco-run: ' "$T/d.err"; } \
            || { ok=0; seen="$seen plan: status $st, ready '$(cat "$T/u2.ready" 2>/dev/null || echo absent)'"; }
        # The GC statistics block (stats builds) holds CPU times: compare the output before it.
        sed '/^=== GC Statistics ===$/,$d' "$T/u1.out" > "$T/u1.cut"
        sed '/^=== GC Statistics ===$/,$d' "$T/d.out" > "$T/u2.cut"
        cmp -s "$T/u1.cut" "$T/u2.cut" || { ok=0; seen="$seen; stdout differs"; }
        if [ "$ok" = 1 ]; then pass spec-uncalled; else fail spec-uncalled "$seen" "$T/d.err"; fi
    else
        skip spec-called
        skip spec-uncalled
    fi
fi

if [ "$failed" -ne 0 ]; then
    echo "eco-run-control: $failed failed"
    exit 1
fi
echo "eco-run-control: all passed"
