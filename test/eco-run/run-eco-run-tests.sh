#!/bin/sh
# The eco-run host's own checks (plans/eco-run-jit-07-host-binary.md, "Tests"): the command line,
# the exit statuses and the ready file (SYS_009 EcoRunHostContract), lazy and eager modes,
# speculation, the lowering report at exit, guest argv, exit paths, deep recursion, a small
# nursery, a closed pipe, parity of a handful of programs with their native executables, and the
# tooling of plans/eco-run-jit-15-tooling-and-release.md (perf map, jitdump, debugger names, the
# crash report).
#
#   usage: run-eco-run-tests.sh <repo-root> <build-dir> <eco-run> <eco-boot-native> <node> <stats>
#                               <cache-tool> [tier [drain]]
#
# With an 8th argument `tier` this is a forced tiering leg
# (plans/eco-run-tiering-06-tier-scheduler.md, 06.5): <eco-run> must be eco-run-tiertest, every run
# is at -O0 with ECO_RUN_TIER=on ECO_RUN_TIER_HOT_MS=0 and ECO_RUN_TIER_TEST_SYNC=1 (each unit is at
# tier 1 before its first call returns, and a program whose tier-1 code did not run fails), or with
# a 9th argument `drain` ECO_RUN_TIER_TEST_DRAIN=1 instead (every queued tier-up lands before the
# exit). ECO_RUN_TIERTEST=<eco-run-tiertest> in the environment enables the cases of the default
# leg that need the test host.
#
# <stats> is 1 when the build has ECO_GC_STATS. The Elm programs of test/eco-run/src are compiled
# by the Stage 1 compiler (compiler/bin/index.js) with the E2E harness's mode flags
# (--optimize --debug), so the input is bytecode MLIR; their native executables are built by
# eco-boot-native from the same MLIR. Prints PASS or FAIL per case, then the counts; exits 1 if a
# case failed. Work folder: <build-dir>/test/eco-run (deleted and recreated).
set -eu

USAGE="usage: run-eco-run-tests.sh <repo-root> <build-dir> <eco-run> <eco-boot-native> <node> <stats> <cache-tool>"
ROOT=${1:?$USAGE}
BUILD=${2:?$USAGE}
R=${3:?$USAGE}
# eco-run with no level is eco's dev mode, which starts at -O0 and tiers (user ruling U8,
# 2026-12-20); the cases were written against plain -O2, the first default, so every run of a
# program names its level ("$R" $LV unless the case is about another), and a run at an explicit
# level does not tier by itself.
BOOT=${4:?$USAGE}
NODE=${5:?$USAGE}
STATS=${6:?$USAGE}
CACHE_TOOL=${7:?$USAGE}
TIERMODE=${8:-}
TIERDRAIN=${9:-}
case "$TIERMODE" in ''|tier) ;; *) echo "$USAGE [tier [drain]]"; exit 2 ;; esac
case "$TIERDRAIN" in ''|drain) ;; *) echo "$USAGE [tier [drain]]"; exit 2 ;; esac
TIERTEST=${ECO_RUN_TIERTEST:-}
WORK="$BUILD/test/eco-run"
M="$ROOT/test/eco-run/mlir"
L="$ROOT/test/codegen/jit_lazy_late_failure.mlir"
NATIVE_MODE="--optimize --debug"
# index.js otherwise loads guida.js from the `build/` preset's tree, not this build's.
GUIDA_JS_PATH="$BUILD/compiler/build-xhr/bin/guida.js"
export GUIDA_JS_PATH
# The variables eco-run reads are the test's to set, case by case.
unset ECO_JIT_EAGER ECO_RUN_SPECULATE ECO_RUN_REPORT_LOWERING ECO_LOWERING_STATS_CSV \
    ECO_JIT_UNIT_MAX_OPS ECO_HEAP_CONFIG ECO_GC_THREAD ECO_RUN_UNIT_LOG 2>/dev/null || true
unset ECO_RUN_CACHE ECO_RUN_CACHE_MAX_SIZE ECO_RUN_CACHE_REPORT ECO_RUN_CACHE_SEED \
    ECO_RUN_CACHE_PRELOAD 2>/dev/null || true
unset ECO_RUN_PERF_MAP ECO_RUN_JITDUMP ECO_RUN_DEBUGGER ECO_RUN_CRASH_REPORT ECO_FP_LEAF \
    JITDUMPDIR 2>/dev/null || true
# Tiering (plans/eco-run-tiering-05-hot-sampler.md): off unless a case turns it on, whatever the
# caller's environment says (every run names its level, and an explicit level does not tier). The tiered leg runs the whole script with ECO_RUN_TESTS_TIER=on:
# every eco-run then tiers (ECO_RUN_TIER=on) with the default detector, which counts entries and
# loop iterations in tier-0 code (count-loops, CGEN_108), and every case must pass as it does
# without; the tiering cases below set or clear the variables themselves.
unset ECO_RUN_TIER ECO_RUN_TIER_HOT_MS 2>/dev/null || true
unset ECO_RUN_TIER_TEST_SELECT ECO_RUN_TIER_TEST_SYNC ECO_RUN_TIER_TEST_DRAIN \
    ECO_RUN_TIER_TEST_HOLD ECO_CALL_CENSUS 2>/dev/null || true
# The detector experiment (plans/eco-run-tiering-06x5-counting-detector.md, CGEN_108): the test
# host's detector variables are off too. A count leg names its detector for the whole script with
# ECO_RUN_TESTS_TIER_DETECT=count|count-loops|both|both-loops, and its threshold with ECO_RUN_TESTS_TIER_HOT_CALLS;
# only eco-run-tiertest reads what they set (ECO_RUN_TIER_TEST_DETECT, ECO_RUN_TIER_TEST_HOT_CALLS).
unset ECO_RUN_TIER_TEST_DETECT ECO_RUN_TIER_TEST_HOT_CALLS ECO_RUN_TIER_TEST_COUNT_SCAN_MS 2>/dev/null || true
# The same for hot loop swapping (plans/eco-run-tiering-08x5-loop-swapping.md, CGEN_109): a leg
# selects it with ECO_RUN_TESTS_TIER_SWAP=check|on|lazy|lazy-check (the lazy forms,
# plans/eco-run-tiering-11-lazy-loop-entries.md, CGEN_110); only eco-run-tiertest reads what that
# sets. (`only` and `lazy-only` need sync mode in every run, so they are legs of the test binary,
# not of this script.)
unset ECO_RUN_TIER_TEST_SWAP ECO_RUN_TIER_TEST_SWAP_LOG ECO_RUN_TIER_TEST_LOOP_AFTER 2>/dev/null || true
# The level of every run that is not about a level: -O2 (the cases were written against it), but
# -O0 in the legs that tier, because a run at -O2 has nothing to tier up to (tier: off (level)).
LV=-O2
if [ "${ECO_RUN_TESTS_TIER:-}" = on ]; then
    ECO_RUN_TIER=on
    export ECO_RUN_TIER
    LV=-O0
    echo "eco-run: tiered leg (ECO_RUN_TIER=on, -O0, the default detector count-loops)"
fi
if [ "$TIERMODE" = tier ]; then
    ECO_RUN_TIER=on
    ECO_RUN_TIER_HOT_MS=0
    export ECO_RUN_TIER ECO_RUN_TIER_HOT_MS
    if [ "$TIERDRAIN" = drain ]; then
        ECO_RUN_TIER_TEST_DRAIN=1
        export ECO_RUN_TIER_TEST_DRAIN
        echo "eco-run: forced tiering leg, drain (ECO_RUN_TIER=on ECO_RUN_TIER_HOT_MS=0 ECO_RUN_TIER_TEST_DRAIN=1, -O0)"
    else
        ECO_RUN_TIER_TEST_SYNC=1
        export ECO_RUN_TIER_TEST_SYNC
        echo "eco-run: forced tiering leg, sync (ECO_RUN_TIER=on ECO_RUN_TIER_HOT_MS=0 ECO_RUN_TIER_TEST_SYNC=1, -O0)"
    fi
    LV=-O0
fi
case "${ECO_RUN_TESTS_TIER_SWAP:-}" in
    '') ;;
    check|on|lazy|lazy-check)
              ECO_RUN_TIER_TEST_SWAP=$ECO_RUN_TESTS_TIER_SWAP
              export ECO_RUN_TIER_TEST_SWAP
              echo "eco-run: loop-swap leg (ECO_RUN_TIER_TEST_SWAP=$ECO_RUN_TIER_TEST_SWAP)" ;;
    *) echo "ECO_RUN_TESTS_TIER_SWAP: expected check, on, lazy or lazy-check"; exit 2 ;;
esac
# Loop swapping is on in lazy mode in every tiered run of eco-run (user ruling U13); the product
# switch ECO_RUN_TIER_SWAP is unset here (a case sets it). SW: the mode eco-run's tier line names;
# TSW: eco-run-tiertest's, where ECO_RUN_TIER_TEST_SWAP overrides the default.
unset ECO_RUN_TIER_SWAP 2>/dev/null || true
SW=lazy
TSW=${ECO_RUN_TIER_TEST_SWAP:-lazy}
if [ -n "${ECO_RUN_TESTS_TIER_DETECT:-}" ]; then
    ECO_RUN_TIER_TEST_DETECT=$ECO_RUN_TESTS_TIER_DETECT
    export ECO_RUN_TIER_TEST_DETECT
    if [ -n "${ECO_RUN_TESTS_TIER_HOT_CALLS:-}" ]; then
        ECO_RUN_TIER_TEST_HOT_CALLS=$ECO_RUN_TESTS_TIER_HOT_CALLS
        export ECO_RUN_TIER_TEST_HOT_CALLS
        # A drain leg with a threshold tiers by count, not by force.
        if [ "$TIERDRAIN" = drain ]; then unset ECO_RUN_TIER_HOT_MS; fi
    fi
    echo "eco-run: detector leg (ECO_RUN_TIER_TEST_DETECT=$ECO_RUN_TIER_TEST_DETECT, hot calls ${ECO_RUN_TIER_TEST_HOT_CALLS:-default}${ECO_RUN_TIER_HOT_MS:+, forced})"
fi

rm -rf "$WORK"
mkdir -p "$WORK"
ulimit -c 0

cases=0
failed=0
# result <name> <ok: 0|1> <what was seen>
result() {
    cases=$((cases + 1))
    if [ "$2" = 1 ]; then
        echo "PASS eco-run/$1"
    else
        echo "FAIL eco-run/$1: $3"
        failed=$((failed + 1))
    fi
}

skip() { echo "SKIP eco-run/$1: $2"; }
# t0 <command>: in a forced tiering leg, runs the command without the tiering variables (untiered);
# otherwise as it is. For the cases that assert what only a tier-0 run shows:
#   speculate-verbose, exit-now-speculate   sync mode turns speculation off, and they assert its lines
#   perf-map-lazy, crash-null, crash-null-all-fp, crash-null-stubs, crash-long-name, crash-null-cached
#                                           they assert the tier-0 symbol names (__eco_body.<f>) of the
#                                           frames of a crash and of the perf map; in tier-1 code the
#                                           names are __eco_hot.<f>, and which units have tiered when
#                                           the crash comes is a matter of timing in the drain leg
t0() { if [ "$TIERMODE" = tier ]; then
           env -u ECO_RUN_TIER -u ECO_RUN_TIER_HOT_MS -u ECO_RUN_TIER_TEST_SYNC -u ECO_RUN_TIER_TEST_DRAIN -u ECO_RUN_TIER_TEST_DETECT -u ECO_RUN_TIER_TEST_HOT_CALLS "$@"
       else "$@"; fi; }
# The same as a command prefix, for run_pid: `env` execs the program, so $pid stays its pid.
if [ "$TIERMODE" = tier ]; then
    T0="env -u ECO_RUN_TIER -u ECO_RUN_TIER_HOT_MS -u ECO_RUN_TIER_TEST_SYNC -u ECO_RUN_TIER_TEST_DRAIN -u ECO_RUN_TIER_TEST_DETECT -u ECO_RUN_TIER_TEST_HOT_CALLS"
else
    T0=
fi
# stdout without the GC statistics block and the blank lines before it
filt_out() { awk '/^=== GC Statistics ===$/ { exit } { buf[n++] = $0 }
  END { while (n > 0 && buf[n-1] == "") n--; for (i = 0; i < n; i++) print buf[i] }' "$1"; }
# stderr without the [gc-stats] lines and blank lines
# and, in a forced tiering leg, without eco-run's own "tier" lines
filt_err() { if [ "$TIERMODE" = tier ]; then grep -v '^\[gc-stats\]' "$1" | grep -v '^$' | grep -v '^eco-run: tier' || true
             else grep -v '^\[gc-stats\]' "$1" | grep -v '^$' || true; fi; }
# every "-- CHECK: x" line of an Elm source appears in the output file, in order
check_lines() { sed -n 's/^-- CHECK: //p' "$1" > "$WORK/check.exp"
  awk 'NR == FNR { want[n++] = $0; next } i < n && index($0, want[i]) { i++ }
       END { exit !(i == n) }' "$WORK/check.exp" "$2"; }
# runs "$@" with stdout, stderr and status into $WORK/<tag>.{out,err,rc}
run() { tag=$1; shift; rc=0; "$@" > "$WORK/$tag.out" 2> "$WORK/$tag.err" || rc=$?; echo $rc > "$WORK/$tag.rc"; }
# the status of a run
st() { cat "$WORK/$1.rc"; }
# the calls column of a phase row of a lowering-stats CSV
csv_calls() { awk -F, -v n="$2" '$1 == "phase" && $2 == n { print $4 }' "$1"; }
# whether a file holds exactly "ready\n" / "failed\n"
is_ready() { [ -f "$1" ] && printf 'ready\n' | cmp -s - "$1"; }
is_failed() { [ -f "$1" ] && printf 'failed\n' | cmp -s - "$1"; }
# the ready file of a case, removed first
ready() { rm -f "$WORK/$1.ready"; echo "$WORK/$1.ready"; }
# whether stderr of a run has a line equal to $2
has_line() { grep -qxF "$2" "$WORK/$1.err"; }
# the expected mode line on this host (M33c)
if [ "$(uname -s)" = Linux ] && [ "$(uname -m)" = x86_64 ]; then LAZY=1; else LAZY=0; fi
mode_line() { if [ $LAZY = 1 ]; then echo "eco-run: lazy: $1"; else echo 'eco-run: lazy: off (platform)'; fi; }

# ========== Inputs ==========

sed 's/37 : i32/125 : i32/' "$M/exit_code.mlir" > "$WORK/exit_125.mlir"
sed 's/37 : i32/255 : i32/' "$M/exit_code.mlir" > "$WORK/exit_255.mlir"

mkdir -p "$WORK/proj/src"
cp "$ROOT/test/eco-system/elm.json" "$WORK/proj/elm.json"
cp "$ROOT"/test/eco-run/src/*.elm "$WORK/proj/src/"
for f in HttpServerMethodsTest HttpServerTestHelp ArgsTest; do
    cp "$ROOT/test/eco-system/src/$f.elm" "$WORK/proj/src/$f.elm"
done
# compile <P>: Stage 1 to $WORK/<P>.mlir; prints the log and returns 1 on failure.
compile() {
    ( cd "$WORK/proj" \
      && { ulimit -s unlimited 2>/dev/null || ulimit -s "$(ulimit -H -s)" 2>/dev/null || true; } \
      && s=$(ulimit -s) && k=500000 \
      && { [ "$s" = unlimited ] || [ $((s / 10 * 9)) -ge $k ] || k=$((s / 10 * 9)); } \
      && "$NODE" --stack-size=$k "$ROOT/compiler/bin/index.js" make "src/$1.elm" $NATIVE_MODE \
           --local-package eco/system="$ROOT/system-kernel" \
           --local-package eco/experimental="$ROOT/experimental-kernel" \
           --output="$WORK/$1.mlir" ) > "$WORK/$1.compile.log" 2>&1 \
        || { cat "$WORK/$1.compile.log"; echo "eco-run: FAILED to compile $1"; rm -f "$WORK/$1.mlir"; return 1; }
}
# native <P>: eco-boot-native to $WORK/<P>.exe; prints the log and returns 1 on failure.
native() {
    "$BOOT" "$WORK/$1.mlir" -o "$WORK/$1.exe" > "$WORK/$1.lower.log" 2>&1 \
        || { tail -20 "$WORK/$1.lower.log"; echo "eco-run: FAILED to lower $1"; rm -f "$WORK/$1.exe"; return 1; }
}
for P in HelloRun ArgsRun ExitRun DeepRecursionRun GcChurnRun PipeRun ArgsTest HttpServerMethodsTest CacheEdit SleepRun TierExitRun TierCacheRun; do
    echo "eco-run: compiling $P"
    compile "$P" || true
done
# The object cache's edit: CacheEdit with one literal changed (sub-plan 13, edit-reuse).
if [ -f "$WORK/CacheEdit.mlir" ]; then
    mv "$WORK/CacheEdit.mlir" "$WORK/CacheEditA.mlir"
    sed 's/^    n \* 37$/    n * 38/' "$WORK/proj/src/CacheEdit.elm" > "$WORK/CacheEdit.elm.b"
    if [ "$(diff "$WORK/proj/src/CacheEdit.elm" "$WORK/CacheEdit.elm.b" | grep -c '^[<>]')" = 2 ]; then
        cp "$WORK/CacheEdit.elm.b" "$WORK/proj/src/CacheEdit.elm"
        compile CacheEdit && mv "$WORK/CacheEdit.mlir" "$WORK/CacheEditB.mlir" || true
    else
        echo "eco-run: the CacheEdit copy does not differ in exactly one line"
    fi
fi
for P in HelloRun ArgsRun ExitRun DeepRecursionRun GcChurnRun PipeRun; do
    if [ -f "$WORK/$P.mlir" ]; then
        echo "eco-run: lowering $P natively"
        native "$P" || true
    fi
done
# have <file>...: every input exists (a failed compile is a FAIL of each case that needs it)
have() { for f in "$@"; do [ -f "$f" ] || return 1; done; }
HELLO="$WORK/HelloRun.mlir"
ARGS="$WORK/ArgsRun.mlir"
EXITP="$WORK/ExitRun.mlir"
DEEP="$WORK/DeepRecursionRun.mlir"
CHURN="$WORK/GcChurnRun.mlir"
PIPE="$WORK/PipeRun.mlir"
SLEEP="$WORK/SleepRun.mlir"
TIEREXIT="$WORK/TierExitRun.mlir"

# ========== Command line ==========

run version "$R" --version
result version "$([ "$(st version)" = 0 ] && head -1 "$WORK/version.out" | grep -q '^eco-run ' && echo 1 || echo 0)" \
    "status $(st version), stdout '$(head -1 "$WORK/version.out")'"

run help "$R" --help
ok=1; [ "$(st help)" = 0 ] || ok=0
for w in 'usage: eco-run' '--jit-threads' '--eager' '--speculate' 'ECO_RUN_SPECULATE'; do
    grep -qF -- "$w" "$WORK/help.out" || ok=0
done
result help $ok "status $(st help)"

run no-args "$R"
result no-args "$([ "$(st no-args)" = 125 ] && grep -q '^eco-run: ' "$WORK/no-args.err" && echo 1 || echo 0)" \
    "status $(st no-args)"

run unknown-option "$R" --bogus x.mlir
result unknown-option "$([ "$(st unknown-option)" = 125 ] && echo 1 || echo 0)" "status $(st unknown-option)"

run removed-split "$R" --split=4 "$M/exit_code.mlir"
run removed-parallel "$R" --parallel-opt=2 "$M/exit_code.mlir"
ok=1
for t in removed-split removed-parallel; do
    [ "$(st $t)" = 125 ] && grep -q 'unknown option' "$WORK/$t.err" || ok=0
done
result removed-options $ok "statuses $(st removed-split) $(st removed-parallel)"

run bad-opt-level "$R" -O7 x.mlir
result bad-opt-level "$([ "$(st bad-opt-level)" = 125 ] && echo 1 || echo 0)" "status $(st bad-opt-level)"

ok=1; seen=
for v in --jit-threads=abc --jit-threads=257 --jit-threads=-1 --jit-threads; do
    run bad-jit-threads "$R" "$v" x.mlir
    seen="$seen $(st bad-jit-threads)"
    [ "$(st bad-jit-threads)" = 125 ] || ok=0
done
result bad-jit-threads $ok "statuses$seen"

ok=1; seen=
for v in 0 256; do
    run jit-threads-bounds "$R" $LV --jit-threads=$v "$M/exit_code.mlir"
    seen="$seen $(st jit-threads-bounds)"
    [ "$(st jit-threads-bounds)" = 37 ] || ok=0
done
result jit-threads-bounds $ok "statuses$seen"

run value-needs-equals "$R" --ready-file x.mlir
result value-needs-equals "$([ "$(st value-needs-equals)" = 125 ] && grep -q 'needs a value' "$WORK/value-needs-equals.err" && echo 1 || echo 0)" \
    "status $(st value-needs-equals)"

# cache-switches: --cache-dir and --no-cache, the later wins (sub-plan 13, Design 6)
run cs1 "$R" $LV --cache-dir="$WORK/c1" "$M/exit_code.mlir"
run cs2 "$R" $LV --no-cache "$M/exit_code.mlir"
run cs3 "$R" $LV --verbose --no-cache --cache-dir="$WORK/c2" "$M/exit_code.mlir"
run cs4 "$R" $LV --verbose --cache-dir="$WORK/c3" --no-cache "$M/exit_code.mlir"
ok=1; seen=""
for t in cs1 cs2 cs3 cs4; do
    [ "$(cat "$WORK/$t.rc")" = 37 ] || { ok=0; seen="$seen $t:rc=$(cat "$WORK/$t.rc")"; }
done
[ -d "$WORK/c1/v1" ] || { ok=0; seen="$seen c1/v1 missing"; }
grep -q '^eco-run: cache: dir ' "$WORK/cs3.err" || { ok=0; seen="$seen cs3 no dir line"; }
! grep -q 'no effect yet' "$WORK/cs3.err" || { ok=0; seen="$seen cs3 no-effect"; }
grep -q '^eco-run: cache: off: --no-cache' "$WORK/cs4.err" || { ok=0; seen="$seen cs4 no off"; }
[ ! -e "$WORK/c3" ] || { ok=0; seen="$seen c3 created"; }
result cache-switches $ok "$seen"

# opt-level: both modes tier by default (plans/eco-run-tiering-10-switch-on.md, user ruling U8).
# Without a level (eco's dev mode) a run starts at -O0 and tiers, and is -O0 throughout when
# tiering is off; --optimize starts at -O0 and tiers, or is -O2 when tiering is off for any reason
# found before the load: it never gives untiered -O0. An explicit -O<n> does not tier by itself;
# the later of --optimize and -O<n> wins.
# The tier variables are cleared for these runs ($NT), so the tiered legs check the same.
# A host on which tiering cannot run gives -O2 with its reason, and the case says which it saw.
NT="env -u ECO_RUN_TIER -u ECO_RUN_TIER_HOT_MS -u ECO_RUN_TIER_TEST_SYNC -u ECO_RUN_TIER_TEST_DRAIN -u ECO_RUN_TIER_TEST_DETECT -u ECO_RUN_TIER_TEST_HOT_CALLS -u ECO_RUN_TIER_TEST_SWAP"
run lv-default $NT "$R" --verbose "$M/exit_code.mlir"
run lv-default-off $NT "$R" --verbose --tier=off "$M/exit_code.mlir"
run lv-default-env-off $NT ECO_RUN_TIER=off "$R" --verbose "$M/exit_code.mlir"
run lv-default-eager $NT "$R" --verbose --eager "$M/exit_code.mlir"
run lv-default-one-thread $NT "$R" --verbose --jit-threads=1 "$M/exit_code.mlir"
run lv-default-census $NT ECO_CALL_CENSUS=1 "$R" --verbose "$M/exit_code.mlir"
run lv-O0 $NT "$R" --verbose -O0 "$M/exit_code.mlir"
run lv-O0-on $NT "$R" --verbose -O0 --tier=on "$M/exit_code.mlir"
run lv-optimize $NT "$R" --verbose --optimize "$M/exit_code.mlir"
run lv-optimize-off $NT "$R" --verbose --optimize --tier=off "$M/exit_code.mlir"
run lv-optimize-env-off $NT ECO_RUN_TIER=off "$R" --verbose --optimize "$M/exit_code.mlir"
run lv-optimize-eager $NT "$R" --verbose --optimize --eager "$M/exit_code.mlir"
run lv-optimize-one-thread $NT "$R" --verbose --optimize --jit-threads=1 "$M/exit_code.mlir"
run lv-optimize-O1 $NT "$R" --verbose --optimize -O1 "$M/exit_code.mlir"
run lv-O1-optimize $NT "$R" --verbose -O1 --optimize "$M/exit_code.mlir"
run lv-O2-on $NT "$R" --verbose -O2 --tier=on "$M/exit_code.mlir"
run lv-hot-ms $NT ECO_RUN_TIER_HOT_MS=5 "$R" --verbose --optimize "$M/exit_code.mlir"
run lv-optimize-census $NT ECO_CALL_CENSUS=1 "$R" --verbose --optimize "$M/exit_code.mlir"
ok=1; seen=""
# lv_is <tag> <level> <tier line after "eco-run: tier: ">: exit status, the level and the tier line
lv_is() { { [ "$(st $1)" = 37 ] && grep -qx "eco-run: preparing $M/exit_code.mlir at -O$2" "$WORK/$1.err" \
        && grep -Eqx "eco-run: tier: $3" "$WORK/$1.err"; } \
    || { ok=0; seen="$seen $1:rc=$(st $1),$(grep '^eco-run: preparing' "$WORK/$1.err" | sed 's/.* at //'),$(grep -m1 '^eco-run: tier: o' "$WORK/$1.err" | sed 's/^eco-run: //')"; }; }
TIER_ON="on \\(to -O2, [12] threads, count-loops, hot 102400 calls, swap $SW\\)"
lv_is lv-O0 0 'off \(default\)'
lv_is lv-optimize-O1 1 'off \(default\)'
lv_is lv-O2-on 2 'off \(level\)'
optimize_branch=
if [ $LAZY = 1 ]; then
    # Dev mode: tiered at -O0, or -O0 with the reason tiering is off. Never another level.
    lv_is lv-default-off 0 'off \(--tier=off\)'
    lv_is lv-default-env-off 0 'off \(ECO_RUN_TIER=off\)'
    lv_is lv-default-eager 0 'off \(eager\)'
    lv_is lv-default-census 0 'off \((census|platform)\)'
    lv_is lv-default-one-thread 0 'off \((one compile thread|platform)\)'
    for t in lv-default lv-O0-on; do
        if grep -q '^eco-run: tier: on ' "$WORK/$t.err"; then
            lv_is $t 0 "$TIER_ON"; dev_branch="tiered at -O0"
        else
            lv_is $t 0 'off \((platform|membarrier|one compile thread)\)'
            dev_branch="-O0, $(grep -m1 '^eco-run: tier: off' "$WORK/$t.err" | sed 's/^eco-run: //')"
        fi
    done
    lv_is lv-optimize-off 2 'off \(--tier=off\)'
    lv_is lv-optimize-env-off 2 'off \(ECO_RUN_TIER=off\)'
    lv_is lv-optimize-eager 2 'off \(eager\)'
    # --optimize, and -O1 --optimize (the later wins): tiered at -O0, or -O2 with a reason this
    # host may give. Never -O0 with tiering off.
    for t in lv-optimize lv-O1-optimize lv-hot-ms; do
        if grep -qx "eco-run: preparing $M/exit_code.mlir at -O0" "$WORK/$t.err"; then
            lv_is $t 0 "$TIER_ON"; optimize_branch="tiered at -O0"
        else
            lv_is $t 2 'off \((platform|membarrier|one compile thread)\)'
            optimize_branch="-O2, $(grep -m1 '^eco-run: tier: off' "$WORK/$t.err" | sed 's/^eco-run: //')"
        fi
    done
    # The call census gives every object an initialiser, so such a run cannot tier: -O2.
    lv_is lv-optimize-census 2 'off \((census|platform)\)'
    # One compile thread: -O2, whatever the host.
    lv_is lv-optimize-one-thread 2 'off \((one compile thread|platform)\)'
    # There is no threshold option under counting: a value other than 0 is named as ignored.
    if grep -qx "eco-run: preparing $M/exit_code.mlir at -O0" "$WORK/lv-hot-ms.err"; then
        grep -qx 'eco-run: tier: ECO_RUN_TIER_HOT_MS=5 ignored (units are hot by count; only 0 has a meaning)' \
            "$WORK/lv-hot-ms.err" || { ok=0; seen="$seen lv-hot-ms:no-ignored-line"; }
    fi
else
    # An eager platform: every dev-mode run is -O0 and every --optimize run -O2, tiering off.
    for t in lv-default lv-default-off lv-default-env-off lv-default-eager lv-default-one-thread lv-default-census lv-O0-on; do
        lv_is $t 0 'off \(.*\)'
    done
    dev_branch="-O0 (not lazy)"
    for t in lv-optimize lv-optimize-off lv-optimize-env-off lv-optimize-eager lv-optimize-one-thread lv-O1-optimize lv-hot-ms lv-optimize-census; do
        lv_is $t 2 'off \(.*\)'
    done
    optimize_branch="-O2 (not lazy)"
fi
grep -qF -- '--optimize' "$WORK/help.out" || { ok=0; seen="$seen help has no --optimize"; }
grep -qF -- 'start every unit at -O0' "$WORK/help.out" || { ok=0; seen="$seen help does not say --optimize starts at -O0"; }
grep -qF -- "as eco's dev mode" "$WORK/help.out" || { ok=0; seen="$seen help does not say what no level means"; }
echo "opt-level: no level on this host: $dev_branch; --optimize: $optimize_branch"
result opt-level $ok "$seen"

if have "$ARGS"; then
    run last-option-wins "$R" -O3 -O0 --jit-threads=3 --jit-threads=1 --program-name=a --program-name=b "$ARGS" -- x
    result last-option-wins "$([ "$(st last-option-wins)" = 0 ] && [ "$(filt_out "$WORK/last-option-wins.out" | head -1)" = '[b]' ] && echo 1 || echo 0)" \
        "status $(st last-option-wins), first line '$(filt_out "$WORK/last-option-wins.out" | head -1)'"
else
    result last-option-wins 0 "ArgsRun did not compile"
fi

run extra-positional "$R" a.mlir b.mlir
result extra-positional "$([ "$(st extra-positional)" = 125 ] && grep -q -- '--' "$WORK/extra-positional.err" && echo 1 || echo 0)" \
    "status $(st extra-positional)"

run stdin-path "$R" -
result stdin-path "$([ "$(st stdin-path)" = 125 ] && echo 1 || echo 0)" "status $(st stdin-path)"

# ========== Failures before main: 125, one "eco-run: " line, no ready file ==========

F=$(ready missing-file)
run missing-file "$R" $LV --ready-file="$F" "$WORK/none.mlir"
result missing-file "$([ "$(st missing-file)" = 125 ] && grep -q '^eco-run: cannot read' "$WORK/missing-file.err" && ! is_ready "$F" && echo 1 || echo 0)" \
    "status $(st missing-file)"

F=$(ready invalid-mlir)
run invalid-mlir "$R" $LV --ready-file="$F" "$M/invalid_syntax.mlir"
result invalid-mlir "$([ "$(st invalid-mlir)" = 125 ] && grep -q '^eco-run: cannot load' "$WORK/invalid-mlir.err" && ! is_ready "$F" && echo 1 || echo 0)" \
    "status $(st invalid-mlir)"

F=$(ready lowering-failure)
run lowering-failure "$R" $LV --ready-file="$F" "$M/unlowerable_op.mlir"
result lowering-failure "$([ "$(st lowering-failure)" = 125 ] && grep -q 'failed to legalize' "$WORK/lowering-failure.err" \
    && grep -q '^eco-run: lowering failed' "$WORK/lowering-failure.err" && ! is_ready "$F" && echo 1 || echo 0)" \
    "status $(st lowering-failure)"

F=$(ready link-failure)
run link-failure "$R" $LV --ready-file="$F" "$M/undefined_symbol.mlir"
result link-failure "$([ "$(st link-failure)" = 125 ] && grep '^eco-run: ' "$WORK/link-failure.err" | grep -q eco_run_test_no_such_function \
    && ! is_ready "$F" && echo 1 || echo 0)" "status $(st link-failure)"

# Tiering 12, B4: the external-name check runs on its own thread and is joined before main. A
# program whose functions and data globals name missing symbols fails before main with every
# missing name in the message of before (taken from the build before B4), whichever start-up stage
# failed first; on the test host the check is held until every other stage has finished or failed
# (ECO_RUN_TIER_TEST_HOLD=extern-check), so the data unit's link fails first and the message is
# still the check's.
EXTERN_MSG='eco-run: Failed to register runtime symbols: Symbols not found in the JIT symbol table: [ eco_run_test_missing_a eco_run_test_missing_b eco_run_test_missing_c eco_run_test_missing_d ]'
extern_ok() { [ "$(st $1)" = 125 ] && [ "$(grep '^eco-run: ' "$WORK/$1.err")" = "$EXTERN_MSG" ] && [ ! -s "$WORK/$1.out" ]; }
run extern-missing "$R" $LV "$M/undefined_symbols_many.mlir"
result extern-missing "$(extern_ok extern-missing && echo 1 || echo 0)" "status $(st extern-missing)"
if [ -n "$TIERTEST" ]; then
    run extern-missing-held env ECO_RUN_TIER_TEST_HOLD=extern-check "$TIERTEST" $LV "$M/undefined_symbols_many.mlir"
    result extern-missing-held "$(extern_ok extern-missing-held && echo 1 || echo 0)" "status $(st extern-missing-held)"
    run extern-none-held env ECO_RUN_TIER_TEST_HOLD=extern-check "$TIERTEST" $LV "$M/exit_code.mlir"
    result extern-none-held "$([ "$(st extern-none-held)" = 37 ] && echo 1 || echo 0)" "status $(st extern-none-held)"
else
    skip extern-missing-held "no eco-run-tiertest (ECO_RUN_TIERTEST)"
fi

# Tiering 12, B2: the stub, slot and counter symbols are defined lazily by a generator; a program
# name that collides with an eager one (a runtime symbol) or with a generated one (a function named
# as another's slot) still fails start, before main, with the duplicate definition of before.
for c in runtime slot; do
    case $c in runtime) want=eco_alloc_int ;; slot) want=__eco_slot.eco_run_test_helper ;; esac
    [ "$(uname -s)" = Darwin ] && want="_$want"
    run symbol-collision-$c "$R" $LV "$M/symbol_collision_$c.mlir"
    result symbol-collision-$c "$([ "$(st symbol-collision-$c)" = 125 ] \
        && [ "$(grep '^eco-run: ' "$WORK/symbol-collision-$c.err")" = "eco-run: In <Absolute Symbols>, duplicate definition of symbol '$want'" ] \
        && echo 1 || echo 0)" "status $(st symbol-collision-$c)"
done

# ========== Modes ==========

run mode-lazy "$R" $LV --verbose "$M/exit_code.mlir"
result mode-lazy "$([ "$(st mode-lazy)" = 37 ] && has_line mode-lazy "$(mode_line on)" && echo 1 || echo 0)" "status $(st mode-lazy)"

run mode-eager-flag "$R" $LV --verbose --eager "$M/exit_code.mlir"
result mode-eager-flag "$([ "$(st mode-eager-flag)" = 37 ] && has_line mode-eager-flag "$(mode_line 'off (--eager)')" && echo 1 || echo 0)" \
    "status $(st mode-eager-flag)"

run mode-eager-env1 env ECO_JIT_EAGER=1 "$R" $LV --verbose "$M/exit_code.mlir"
run mode-eager-env0 env ECO_JIT_EAGER=0 "$R" $LV --verbose "$M/exit_code.mlir"
result mode-eager-env "$([ "$(st mode-eager-env1)" = 37 ] && [ "$(st mode-eager-env0)" = 37 ] \
    && has_line mode-eager-env1 "$(mode_line 'off (ECO_JIT_EAGER=1)')" && has_line mode-eager-env0 "$(mode_line on)" && echo 1 || echo 0)" \
    "statuses $(st mode-eager-env1) $(st mode-eager-env0)"

# ========== Exit statuses and the ready file ==========

F=$(ready exit-code)
run exit-code "$R" $LV --ready-file="$F" "$M/exit_code.mlir"
result exit-code "$([ "$(st exit-code)" = 37 ] && is_ready "$F" && echo 1 || echo 0)" "status $(st exit-code)"

F=$(ready exit-code-eager)
run exit-code-eager "$R" $LV --ready-file="$F" --eager "$M/exit_code.mlir"
result exit-code-eager "$([ "$(st exit-code-eager)" = 37 ] && is_ready "$F" && echo 1 || echo 0)" "status $(st exit-code-eager)"

F=$(ready exit-125-is-guest)
run exit-125-is-guest "$R" $LV --ready-file="$F" "$WORK/exit_125.mlir"
result exit-125-is-guest "$([ "$(st exit-125-is-guest)" = 125 ] && is_ready "$F" && echo 1 || echo 0)" "status $(st exit-125-is-guest)"

F=$(ready exit-255)
run exit-255 "$R" $LV --ready-file="$F" "$WORK/exit_255.mlir"
result exit-255 "$([ "$(st exit-255)" = 255 ] && is_ready "$F" && echo 1 || echo 0)" "status $(st exit-255)"

run ready-file-unwritable "$R" $LV --ready-file="$WORK/no/such/dir/r" "$M/exit_code.mlir"
result ready-file-unwritable "$([ "$(st ready-file-unwritable)" = 125 ] && grep -q '^eco-run: cannot write' "$WORK/ready-file-unwritable.err" && echo 1 || echo 0)" \
    "status $(st ready-file-unwritable)"

# 91: the init unit's stack-map section came too late; 92, 93, 94: the fixture is broken.
for lv in O0 O2; do
    run init-$lv "$R" -$lv "$M/init_globals_gc.mlir"
    result init-globals-order-$lv "$([ "$(st init-$lv)" = 0 ] && echo 1 || echo 0)" "status $(st init-$lv)"
    run init-$lv-eager "$R" -$lv --eager "$M/init_globals_gc.mlir"
    result init-globals-order-$lv-eager "$([ "$(st init-$lv-eager)" = 0 ] && echo 1 || echo 0)" "status $(st init-$lv-eager)"
done

# ========== Failures after main (M33g): 125, one line, the ready file rewritten to "failed" ==========

# late_eager <tag> <ready>: what a failure of @broken's unit before main looks like
late_eager() {
    [ "$(st $1)" = 125 ] && grep -q '^eco-run: ' "$WORK/$1.err" \
        && ! grep -q '^eco-run: guest main after' "$WORK/$1.err" && [ ! -e "$2" ]
}
# late_lazy <tag> <ready>: one "cannot lower or link" line, after main, and the ready file failed
late_lazy() {
    [ "$(st $1)" = 125 ] && [ "$(grep -c '^eco-run: cannot lower or link ' "$WORK/$1.err")" = 1 ] && is_failed "$2"
}
F=$(ready late-lowering-failure)
run late-lowering-failure "$R" $LV --ready-file="$F" --verbose "$L"
if [ $LAZY = 1 ]; then
    order=$(awk '/^eco-run: guest main after/ { m = NR } /^eco-run: cannot lower or link / { f = NR }
                 END { print (m > 0 && f > m) ? 1 : 0 }' "$WORK/late-lowering-failure.err")
    result late-lowering-failure "$(late_lazy late-lowering-failure "$F" && [ "$order" = 1 ] && echo 1 || echo 0)" \
        "status $(st late-lowering-failure), order $order, $(filt_err "$WORK/late-lowering-failure.err" | tail -1)"
else
    result late-lowering-failure "$(late_eager late-lowering-failure "$F" && echo 1 || echo 0)" "status $(st late-lowering-failure)"
fi

F=$(ready late-lowering-failure-eager)
run late-lowering-failure-eager "$R" $LV --ready-file="$F" --verbose --eager "$L"
result late-lowering-failure-eager "$(late_eager late-lowering-failure-eager "$F" && echo 1 || echo 0)" \
    "status $(st late-lowering-failure-eager), $(filt_err "$WORK/late-lowering-failure-eager.err" | tail -1)"

F=$(ready late-lowering-failure-speculate)
run late-lowering-failure-speculate "$R" $LV --ready-file="$F" --speculate=plan --jit-threads=4 "$L"
if [ $LAZY = 1 ]; then
    result late-lowering-failure-speculate "$(late_lazy late-lowering-failure-speculate "$F" && echo 1 || echo 0)" \
        "status $(st late-lowering-failure-speculate)"
else
    result late-lowering-failure-speculate "$(late_eager late-lowering-failure-speculate "$F" && echo 1 || echo 0)" \
        "status $(st late-lowering-failure-speculate)"
fi

if [ $LAZY = 1 ]; then
    # 06's fixture: @bad is reachable, never called; its speculative failure changes nothing. The
    # verbose exit line appears only if a speculative job reached @bad before exit (timing).
    F=$(ready spec-failure-uncalled)
    run spec-failure-uncalled "$R" $LV --ready-file="$F" --verbose --speculate=plan --jit-threads=4 \
        "$ROOT/test/codegen/jit_spec_failure_uncalled.mlir"
    ok=0
    if [ "$(st spec-failure-uncalled)" = 0 ] && is_ready "$F" \
        && ! grep -q '^eco-run: cannot lower or link' "$WORK/spec-failure-uncalled.err"; then
        ok=1
        if grep -q '^eco-run: speculative lowering failed' "$WORK/spec-failure-uncalled.err" \
            && ! has_line spec-failure-uncalled 'eco-run: speculative lowering failed for 1 units (lowered on first call)'; then
            ok=0
        fi
    fi
    result spec-failure-uncalled $ok "status $(st spec-failure-uncalled), $(filt_err "$WORK/spec-failure-uncalled.err" | grep speculative || true)"
fi

# ========== Speculation (06) ==========

ok=1; seen=
for v in --speculate=off --speculate=plan --speculate=refs; do
    run speculate-option "$R" $LV "$v" "$M/exit_code.mlir"
    seen="$seen $(st speculate-option)"; [ "$(st speculate-option)" = 37 ] || ok=0
done
run speculate-option "$R" $LV --speculate=off --speculate=plan "$M/exit_code.mlir"
seen="$seen $(st speculate-option)"; [ "$(st speculate-option)" = 37 ] || ok=0
result speculate-option $ok "statuses$seen"

run bad-spec1 "$R" $LV --speculate=fast "$M/exit_code.mlir"
run bad-spec2 "$R" $LV --speculate "$M/exit_code.mlir"
run bad-spec3 env ECO_RUN_SPECULATE=fast "$R" $LV "$M/exit_code.mlir"
run bad-spec4 env ECO_RUN_SPECULATE= "$R" $LV "$M/exit_code.mlir"
ok=1
for t in bad-spec1 bad-spec2 bad-spec3 bad-spec4; do [ "$(st $t)" = 125 ] || ok=0; done
grep -qF "eco-run: ECO_RUN_SPECULATE: expected off, plan or refs, got 'fast'" "$WORK/bad-spec3.err" || ok=0
result bad-speculate $ok "statuses $(st bad-spec1) $(st bad-spec2) $(st bad-spec3) $(st bad-spec4)"

if [ $LAZY = 1 ]; then
    run sv1 t0 "$R" $LV --verbose --speculate=plan --jit-threads=2 "$M/exit_code.mlir"
    run sv2 t0 "$R" $LV --verbose --eager --speculate=plan "$M/exit_code.mlir"
    run sv3 t0 "$R" $LV --verbose --speculate=plan --jit-threads=1 "$M/exit_code.mlir"
    run sv4 t0 env ECO_RUN_SPECULATE=off "$R" $LV --verbose --jit-threads=2 "$M/exit_code.mlir"
    ok=1
    for t in sv1 sv2 sv3 sv4; do [ "$(st $t)" = 37 ] || ok=0; done
    has_line sv1 'eco-run: speculate: plan' || ok=0
    has_line sv2 'eco-run: speculate: off (eager)' || ok=0
    has_line sv3 'eco-run: speculate: off (one compile thread)' || ok=0
    has_line sv4 'eco-run: speculate: off' || ok=0
    result speculate-verbose $ok "statuses $(st sv1) $(st sv2) $(st sv3) $(st sv4)"
else
    run sv1 "$R" $LV --verbose "$M/exit_code.mlir"
    result speculate-verbose "$([ "$(st sv1)" = 37 ] && has_line sv1 'eco-run: speculate: off (platform)' && echo 1 || echo 0)" "status $(st sv1)"
fi

# ========== Tiering: hot detection (tiering 05) and tier-up (tiering 06) ==========

# Without the tiering variables, whatever leg this is.
notier() { env -u ECO_RUN_TIER -u ECO_RUN_TIER_HOT_MS -u ECO_RUN_TIER_TEST_SYNC -u ECO_RUN_TIER_TEST_DRAIN -u ECO_RUN_TIER_TEST_DETECT -u ECO_RUN_TIER_TEST_HOT_CALLS "$@"; }
# In the signal storm leg (test/scripts/run-signal-storm.sh) the storm hook owns signal 61 for the
# whole run. The default detector counts and uses no signal, so a run asked to tier tiers there
# as anywhere. Only the sampler (a test-host choice, ECO_RUN_TIER_TEST_DETECT=sample) never shares
# the signal: it refuses to start, and its run goes on untiered with reason `timer` (SYS_014);
# the sampler's cases below expect exactly that there.
if [ -n "${ECO_TEST_SIGNAL_STORM_HZ:-}" ]; then STORM=1; else STORM=0; fi
# the "tier:" lines of a run's stderr
tier_lines() { grep '^eco-run: tier: ' "$WORK/$1.err" || true; }
# has_tier_on <tag> [forced]: the load's line under the default detector,
# "tier: on (to -O2, <k> threads, count-loops, hot <n> calls[, forced], swap <mode>)"; the mode
# is $SW unless a third argument names it
has_tier_on() { grep -Eqx "eco-run: tier: on \(to -O2, [12] threads, count-loops, hot 102400 calls${2:+, $2}, swap ${3:-$SW}\)" "$WORK/$1.err"; }

if [ "$TIERMODE" = tier ]; then
    skip tiering-cases "a forced tiering leg: the tiering cases set their own variables and run in the default leg"
else

run tv-default notier "$R" -O0 --verbose "$M/exit_code.mlir"
run tv-flag-off notier "$R" -O0 --verbose --tier=on --tier=off "$M/exit_code.mlir"
run tv-env-off notier env ECO_RUN_TIER=off "$R" -O0 --verbose "$M/exit_code.mlir"
run tv-flag-beats-env notier env ECO_RUN_TIER=on "$R" -O0 --verbose --tier=off "$M/exit_code.mlir"
ok=1
for t in tv-default tv-flag-off tv-env-off tv-flag-beats-env; do [ "$(st $t)" = 37 ] || ok=0; done
has_line tv-default 'eco-run: tier: off (default)' || ok=0
has_line tv-flag-off 'eco-run: tier: off (--tier=off)' || ok=0
has_line tv-env-off 'eco-run: tier: off (ECO_RUN_TIER=off)' || ok=0
has_line tv-flag-beats-env 'eco-run: tier: off (--tier=off)' || ok=0
for t in tv-default tv-flag-off tv-env-off tv-flag-beats-env; do [ "$(tier_lines $t | wc -l)" = 1 ] || ok=0; done
result tier-off-verbose $ok "'$(tier_lines tv-default)' '$(tier_lines tv-flag-off)' '$(tier_lines tv-env-off)' '$(tier_lines tv-flag-beats-env)'"

if [ $LAZY = 1 ]; then
    run tv-on notier "$R" -O0 --verbose --tier=on "$M/exit_code.mlir"
    run tv-off-on notier "$R" -O0 --verbose --tier=off --tier=on "$M/exit_code.mlir"
    run tv-env-on notier env ECO_RUN_TIER=on "$R" -O0 --verbose "$M/exit_code.mlir"
    run tv-flag-on-env-off notier env ECO_RUN_TIER=off "$R" -O0 --verbose --tier=on "$M/exit_code.mlir"
    run tv-hot notier env ECO_RUN_TIER_HOT_MS=25 "$R" -O0 --verbose --tier=on "$M/exit_code.mlir"
    run tv-forced notier env ECO_RUN_TIER_HOT_MS=0 "$R" -O0 --verbose --tier=on "$M/exit_code.mlir"
    ok=1
    for t in tv-on tv-off-on tv-env-on tv-flag-on-env-off tv-hot tv-forced; do [ "$(st $t)" = 37 ] || ok=0; done
    for t in tv-on tv-off-on tv-env-on tv-flag-on-env-off; do
        has_tier_on $t || ok=0
        # the exit lines: counts, never a time asserted. The same under the storm: counting
        # needs no signal.
        grep -Eq '^eco-run: tier: count-loops: [0-9]+ units over 102400 calls$' "$WORK/$t.err" || ok=0
        grep -Eq '^eco-run: tier: [0-9]+ units tiered up of [0-9]+ queued \([0-9]+ abandoned, [0-9]+ cancelled\), ' \
            "$WORK/$t.err" || ok=0
        grep -q '^eco-run: tier: off' "$WORK/$t.err" && ok=0
        grep -q '^eco-run: tier: [0-9]* samples' "$WORK/$t.err" && ok=0
    done
    # theta plays no part under a counting detector, except that 0 forces every unit
    has_tier_on tv-hot || ok=0
    has_tier_on tv-forced forced || ok=0
    result tier-verbose-on $ok "'$(tier_lines tv-on | head -1)' '$(tier_lines tv-hot | head -1)' '$(tier_lines tv-forced | head -1)'"

    # The product loop-swap switch (user ruling U13): lazy by default (tv-on above), off on
    # request; the default also in optimized mode; no tier line names it when tiering is off.
    run tv-swap-off notier env ECO_RUN_TIER_SWAP=off "$R" -O0 --verbose --tier=on "$M/exit_code.mlir"
    run tv-swap-lazy notier env ECO_RUN_TIER_SWAP=lazy "$R" --optimize --verbose "$M/exit_code.mlir"
    ok=1
    for t in tv-swap-off tv-swap-lazy; do [ "$(st $t)" = 37 ] || ok=0; done
    has_tier_on tv-swap-off "" off || ok=0
    has_tier_on tv-swap-lazy "" lazy || ok=0
    grep -q '^eco-run: tier: swap off' "$WORK/tv-swap-off.err" && ok=0
    result tier-swap-switch $ok "'$(tier_lines tv-swap-off | head -1)' '$(tier_lines tv-swap-lazy | head -1)'"

    # Each reason tiering is resolved off at the load (HEAP_106), one line each.
    run tvo-level notier "$R" -O2 --verbose --tier=on "$M/exit_code.mlir"
    run tvo-level3 notier "$R" -O3 --verbose --tier=on "$M/exit_code.mlir"
    run tvo-eager notier "$R" -O0 --verbose --eager --tier=on "$M/exit_code.mlir"
    run tvo-one notier "$R" -O0 --verbose --jit-threads=1 --tier=on "$M/exit_code.mlir"
    run tvo-census notier env ECO_CALL_CENSUS=1 "$R" -O0 --verbose --tier=on "$M/exit_code.mlir"
    ok=1
    for t in tvo-level tvo-level3 tvo-eager tvo-one tvo-census; do
        [ "$(st $t)" = 37 ] || ok=0
        [ "$(tier_lines $t | wc -l)" = 1 ] || ok=0
    done
    has_line tvo-level 'eco-run: tier: off (level)' || ok=0
    has_line tvo-level3 'eco-run: tier: off (level)' || ok=0
    has_line tvo-eager 'eco-run: tier: off (eager)' || ok=0
    has_line tvo-one 'eco-run: tier: off (one compile thread)' || ok=0
    has_line tvo-census 'eco-run: tier: off (census)' || ok=0
    result tier-verbose-off $ok "'$(tier_lines tvo-level)' '$(tier_lines tvo-eager)' '$(tier_lines tvo-one)' '$(tier_lines tvo-census)'"
else
    run tv-on notier "$R" -O0 --verbose --tier=on "$M/exit_code.mlir"
    result tier-verbose-on "$([ "$(st tv-on)" = 37 ] && has_line tv-on 'eco-run: tier: off (platform)' && echo 1 || echo 0)" "status $(st tv-on)"
    result tier-swap-switch 1 "tiering is off on this platform"
fi

run bad-tier1 notier "$R" -O0 --tier=maybe "$M/exit_code.mlir"
run bad-tier2 notier "$R" -O0 --tier "$M/exit_code.mlir"
run bad-tier3 notier env ECO_RUN_TIER=maybe "$R" -O0 "$M/exit_code.mlir"
run bad-tier4 notier env ECO_RUN_TIER= "$R" -O0 "$M/exit_code.mlir"
run bad-tier5 notier env ECO_RUN_TIER_HOT_MS=x "$R" -O0 "$M/exit_code.mlir"
run bad-tier6 notier env ECO_RUN_TIER_HOT_MS=3600001 "$R" -O0 --tier=on "$M/exit_code.mlir"
run bad-tier7 notier env ECO_RUN_TIER_SWAP=eager "$R" -O0 "$M/exit_code.mlir"
ok=1
for t in bad-tier1 bad-tier2 bad-tier3 bad-tier4 bad-tier5 bad-tier6 bad-tier7; do
    [ "$(st $t)" = 125 ] || ok=0
    [ "$(filt_err "$WORK/$t.err" | grep -c '^eco-run: ')" -le 2 ] || ok=0
done
grep -qxF "eco-run: --tier expects off or on, not 'maybe'" "$WORK/bad-tier1.err" || ok=0
grep -qxF "eco-run: ECO_RUN_TIER: expected off or on, got 'maybe'" "$WORK/bad-tier3.err" || ok=0
grep -qxF "eco-run: ECO_RUN_TIER_HOT_MS: expected a whole number of milliseconds, got 'x'" "$WORK/bad-tier5.err" || ok=0
grep -qxF "eco-run: ECO_RUN_TIER_HOT_MS: expected a whole number of milliseconds, got '3600001'" "$WORK/bad-tier6.err" || ok=0
grep -qxF "eco-run: ECO_RUN_TIER_SWAP: expected off or lazy, got 'eager'" "$WORK/bad-tier7.err" || ok=0
# a good value is accepted with tiering off, too
run tier-hot-off notier env ECO_RUN_TIER_HOT_MS=0 "$R" -O0 "$M/exit_code.mlir"
[ "$(st tier-hot-off)" = 37 ] || ok=0
# the shipped host does not read the test host's variables (a detector leg runs the test host,
# which reads them and refuses the bad values)
run tier-test-var-ignored notier env ECO_RUN_TIER_TEST_HOLD=bogus ECO_RUN_TIER_TEST_SYNC=bogus "$R" -O0 --tier=on "$M/exit_code.mlir"
if [ -n "${ECO_RUN_TESTS_TIER_DETECT:-}" ] && [ "$TIERMODE" != tier ]; then
    [ "$(st tier-test-var-ignored)" = 125 ] || ok=0
else
    [ "$(st tier-test-var-ignored)" = 37 ] || ok=0
fi
result bad-tier $ok "statuses $(st bad-tier1) $(st bad-tier2) $(st bad-tier3) $(st bad-tier4) $(st bad-tier5) $(st bad-tier6) $(st tier-hot-off) $(st tier-test-var-ignored)"

if [ $LAZY = 1 ] && have "$CHURN" "$HELLO"; then
    # The report rows: tiering 1 and the samples with it on, 0 and 0 with it off (also by
    # default, R-J), and the three tier-up rows either way.
    run tier-report-on notier env ECO_LOWERING_STATS_CSV="$WORK/tr-on.csv" "$R" -O0 --report-lowering --tier=on "$CHURN"
    run tier-report-off notier env ECO_LOWERING_STATS_CSV="$WORK/tr-off.csv" "$R" -O0 --report-lowering "$CHURN"
    run tier-report-forced notier env ECO_RUN_TIER_HOT_MS=0 ECO_LOWERING_STATS_CSV="$WORK/tr-forced.csv" "$R" -O0 --report-lowering --tier=on "$CHURN"
    ok=1; why=
    [ "$(st tier-report-on)" = 0 ] && [ "$(st tier-report-off)" = 0 ] && [ "$(st tier-report-forced)" = 0 ] || { ok=0; why="$why status"; }
    [ "$(csv_calls "$WORK/tr-on.csv" 'eco-run: tiering')" = 1 ] || { ok=0; why="$why tiering-on"; }
    [ -n "$(csv_calls "$WORK/tr-on.csv" 'eco-run: tier samples')" ] || { ok=0; why="$why samples-row"; }
    [ "$(csv_calls "$WORK/tr-off.csv" 'eco-run: tiering')" = 0 ] || { ok=0; why="$why tiering-off"; }
    [ "$(csv_calls "$WORK/tr-off.csv" 'eco-run: tier samples')" = 0 ] || { ok=0; why="$why samples-off"; }
    [ "$(csv_calls "$WORK/tr-off.csv" 'eco-run: tier-up units')" = 0 ] || { ok=0; why="$why tier-up-off"; }
    [ "$(csv_calls "$WORK/tr-off.csv" 'eco-run: tier-up units abandoned')" = 0 ] || { ok=0; why="$why abandoned-off"; }
    [ "$(csv_calls "$WORK/tr-off.csv" 'eco-run: tier exit wait')" = 0 ] || { ok=0; why="$why exit-wait-off"; }
    for row in 'eco-run: tier-up units' 'eco-run: tier-up units abandoned' 'eco-run: tier exit wait'; do
        [ -n "$(csv_calls "$WORK/tr-on.csv" "$row")" ] || { ok=0; why="$why on:$row"; }
        [ -n "$(csv_calls "$WORK/tr-forced.csv" "$row")" ] || { ok=0; why="$why forced:$row"; }
    done
    # forced mode needs no detection at all
    [ "$(csv_calls "$WORK/tr-forced.csv" 'eco-run: tiering')" = 1 ] || { ok=0; why="$why tiering-forced"; }
    grep -qF 'eco-run: tiering' "$WORK/tier-report-on.err" || { ok=0; why="$why row-in-report"; }
    grep -qF 'eco-run: tier-up units' "$WORK/tier-report-on.err" || { ok=0; why="$why tier-up-row-in-report"; }
    [ "$(filt_out "$WORK/tier-report-on.out")" = "$(filt_out "$WORK/tier-report-off.out")" ] || { ok=0; why="$why stdout"; }
    [ "$(filt_out "$WORK/tier-report-forced.out")" = "$(filt_out "$WORK/tier-report-off.out")" ] || { ok=0; why="$why stdout-forced"; }
    result tier-report $ok "failed:$why"

    # The unit log: hot.csv with tiering on, none (and a stale one removed) with it off, and the
    # first-line keys of events.csv either way.
    rm -rf "$WORK/tlog"; mkdir -p "$WORK/tlog"
    echo stale > "$WORK/tlog/off.hot.csv"
    run tier-log-on notier env ECO_RUN_UNIT_LOG="$WORK/tlog/on" "$R" -O0 --tier=on "$CHURN"
    run tier-log-off notier env ECO_RUN_UNIT_LOG="$WORK/tlog/off" "$R" -O0 "$CHURN"
    ok=1; why=
    [ "$(st tier-log-on)" = 0 ] && [ "$(st tier-log-off)" = 0 ] || { ok=0; why="$why status"; }
    # The default detector's hot.csv (the same under the storm): no samples, the counting
    # pairs, and a `calls` column.
    first=$(head -1 "$WORK/tlog/on.hot.csv" 2>/dev/null || true)
    echo "$first" | grep -Eq \
        '^# eco-run hot samples v1 period_ns=0 samples=0 weight=0 dropped=0 stray=0 overlaps=0 log_full=0 host_s=[0-9.]+ engine_s=[0-9.]+ theta_ms=[0-9]+ tier1_s=[0-9.]+ detect=count-loops hot_calls=102400 counted=[1-9][0-9]* scans=[0-9]+$' \
        || { ok=0; why="$why first-line '$first'"; }
    [ "$(sed -n 2p "$WORK/tlog/on.hot.csv" 2>/dev/null || true)" = 'unit,samples,cpu_s,state,over_s,calls' ] || { ok=0; why="$why header"; }
    # every row: a unit, no samples, a tier state, a time or nothing, and a count; a cold unit
    # was never found hot
    awk -F, 'NR > 2 && !(NF == 6 && $1 ~ /^[0-9]+$/ && $2 == "0" && $3 ~ /^[0-9]+\.[0-9]+$/ &&
                         $4 ~ /^(ineligible|cold|queued|lowering|linking|hot|abandoned|cancelled)$/ &&
                         ($5 ~ /^[0-9]+\.[0-9]+$/ || $5 == "") && !($4 == "cold" && $5 != "") &&
                         $6 ~ /^[0-9]+$/) { bad = 1 }
             END { exit bad }' "$WORK/tlog/on.hot.csv" 2>/dev/null || { ok=0; why="$why rows"; }
    [ ! -e "$WORK/tlog/off.hot.csv" ] || { ok=0; why="$why stale-hot-csv"; }
    head -1 "$WORK/tlog/on.events.csv" | grep -Eq ' spec_threads=[0-9]+ tier=on tier_hot_ms=10 tier_level=2 tier_threads=[12] tier_eligible=[0-9]+ tier_detect=count-loops tier_hot_calls=102400( tier_swap=[a-z-]+)?$' || { ok=0; why="$why events-on"; }
    head -1 "$WORK/tlog/off.events.csv" | grep -Eq ' spec_threads=[0-9]+ tier=off tier_hot_ms=10 tier_level=2 tier_threads=0 tier_eligible=[0-9]+$' || { ok=0; why="$why events-off"; }
    for f in functions plan code objects; do
        [ -f "$WORK/tlog/on.$f.csv" ] && [ -f "$WORK/tlog/off.$f.csv" ] || { ok=0; why="$why $f.csv"; }
    done
    # Tiering changes no plan: the two runs cut the same units.
    cmp -s "$WORK/tlog/on.plan.csv" "$WORK/tlog/off.plan.csv" || { ok=0; why="$why plan"; }
    cmp -s "$WORK/tlog/on.functions.csv" "$WORK/tlog/off.functions.csv" || { ok=0; why="$why functions"; }
    # code.csv has the tier column, 0 on every row of an untiered run; no tier row, no hot object
    [ "$(head -1 "$WORK/tlog/off.code.csv")" = 'function,start,size,tier' ] || { ok=0; why="$why code-header"; }
    awk -F, 'NR > 1 && $4 != "0" { bad = 1 } END { exit bad }' "$WORK/tlog/off.code.csv" || { ok=0; why="$why code-off-tier"; }
    grep -q ',tier,' "$WORK/tlog/off.events.csv" && { ok=0; why="$why tier-row-off"; }
    grep -q '^hot,' "$WORK/tlog/off.objects.csv" && { ok=0; why="$why hot-object-off"; }
    grep -q 'tier-check' "$WORK/tlog/off.events.csv" && { ok=0; why="$why tier-check-off"; }
    result tier-unit-log-counting $ok "failed:$why"

    # The same output and status untiered, tiered by the default detector, and with every eligible unit
    # forced hot and no drain (the tier-ups land, or are cancelled, wherever the exit finds them).
    ok=1; why=
    tier_same() { name=$1; shift
        run "ts-$name-off" notier "$R" -O0 "$@"
        run "ts-$name-on" notier "$R" -O0 --tier=on "$@"
        run "ts-$name-forced" notier env ECO_RUN_TIER_HOT_MS=0 "$R" -O0 --tier=on "$@"
        for v in on forced; do
            [ "$(st "ts-$name-off")" = "$(st "ts-$name-$v")" ] || { ok=0; why="$why $name-$v-status"; }
            [ "$(filt_out "$WORK/ts-$name-off.out")" = "$(filt_out "$WORK/ts-$name-$v.out")" ] || { ok=0; why="$why $name-$v-stdout"; }
            [ "$(filt_err "$WORK/ts-$name-off.err")" = "$(filt_err "$WORK/ts-$name-$v.err")" ] || { ok=0; why="$why $name-$v-stderr"; }
        done
    }
    tier_same hello "$HELLO"
    tier_same churn "$CHURN"
    if have "$ARGS"; then tier_same args "$ARGS" -- a 'b c' ''; else ok=0; why="$why no-ArgsRun"; fi
    if have "$EXITP"; then tier_same exit "$EXITP" -- now 4; else ok=0; why="$why no-ExitRun"; fi
    if have "$DEEP"; then tier_same deep "$DEEP" -- 1000; else ok=0; why="$why no-DeepRecursionRun"; fi
    if have "$TIEREXIT"; then tier_same tierexit "$TIEREXIT" -- 20000 set 3; else ok=0; why="$why no-TierExitRun"; fi
    result tier-forced-no-drain $ok "failed:$why"
elif [ $LAZY = 1 ]; then
    for c in tier-report tier-unit-log-counting tier-forced-no-drain; do result $c 0 "GcChurnRun or HelloRun did not compile"; done
fi

# The cases that need the test host (eco-run-tiertest, ECO_RUN_TIERTEST): sync mode, the unit
# log's tier rows, and the exit with a tier job in flight.
if [ $LAZY = 1 ] && [ -n "$TIERTEST" ] && have "$CHURN" "$TIEREXIT"; then
    TT="$TIERTEST"
    tt() { notier env ECO_RUN_TIER_HOT_MS=0 "$@"; }
    # Sync mode: every eligible unit runs its tier-1 code from its first call (the host's check
    # passes), and the output is the untiered run's.
    run tts-off notier "$R" -O0 "$CHURN"
    run tts-sync tt env ECO_RUN_TIER_TEST_SYNC=1 ECO_RUN_UNIT_LOG="$WORK/tlog/sync" "$TT" -O0 --tier=on --verbose "$CHURN"
    ok=1; why=
    [ "$(st tts-sync)" = 0 ] && [ "$(st tts-off)" = 0 ] || { ok=0; why="$why status $(st tts-sync)"; }
    [ "$(filt_out "$WORK/tts-off.out")" = "$(filt_out "$WORK/tts-sync.out")" ] || { ok=0; why="$why stdout"; }
    grep -q '^eco-run: tier test:' "$WORK/tts-sync.err" && { ok=0; why="$why check-line"; }
    grep -Eq '^-5,tier-check,,[0-9.]+,,,,,,,none,entries=[1-9][0-9]* first_calls_tier0=0 published=[1-9][0-9]*$' \
        "$WORK/tlog/sync.events.csv" || { ok=0; why="$why tier-check-row"; }
    result tier-sync-ran $ok "failed:$why; $(grep tier-check "$WORK/tlog/sync.events.csv" 2>/dev/null || true)"

    # The unit log of that run: a `tier` row per tier job with its times in order, tier-1 code
    # rows that repeat a tier-0 function, `hot` objects, and hot.csv's state.
    ok=1; why=
    L="$WORK/tlog/sync"
    hotrows=$(awk -F, '$2 == "tier" && $12 == "hot"' "$L.events.csv" | wc -l)
    [ "$hotrows" -ge 1 ] || { ok=0; why="$why no-hot-row"; }
    awk -F, '$2 == "tier" { if ($12 !~ /^(hot|abandoned|cancelled|fatal)$/ || $3 != "" || $11 !~ /^(none|hit|miss)$/) bad = 1
                            if ($12 == "hot" && !($4 != "" && $5 != "" && $6 != "" && $7 != "" &&
                                                  $4 + 0 <= $5 + 0 && $5 + 0 <= $6 + 0 && $6 + 0 <= $7 + 0 && $10 + 0 > 0)) bad = 1 }
             END { exit bad }' "$L.events.csv" || { ok=0; why="$why tier-rows"; }
    [ "$(grep -c '^hot,' "$L.objects.csv")" = "$hotrows" ] || { ok=0; why="$why hot-objects"; }
    # every tier-1 code row repeats the function of a tier-0 row
    awk -F, 'NR > 1 && $4 == "0" { t0[$1] = 1 } NR > 1 && $4 == "1" { n++; if (!($1 in t0)) bad = 1 }
             NR > 1 && $4 != "0" && $4 != "1" { bad = 1 } END { exit (bad || n == 0) }' "$L.code.csv" || { ok=0; why="$why code-rows"; }
    # one tier row per unit at most, and each hot unit published once
    [ -z "$(awk -F, '$2 == "tier" { print $1 }' "$L.events.csv" | sort | uniq -d)" ] || { ok=0; why="$why duplicate-tier-row"; }
    pub=$(sed -n 's/.* published=\([0-9]*\)$/\1/p' "$L.events.csv")
    [ "$pub" = "$hotrows" ] || { ok=0; why="$why published $pub rows $hotrows"; }
    head -1 "$L.events.csv" | grep -Eq ' tier=on tier_hot_ms=0 tier_level=2 tier_threads=[12] tier_eligible=[0-9]+ tier_detect=count-loops tier_hot_calls=102400( tier_swap=[a-z-]+)?$' || { ok=0; why="$why header"; }
    result tier-unit-log $ok "failed:$why"

    # The exit with a tier job in flight (HEAP_106): each way a program ends. The job is held at
    # the start of its lowering until the exit cancels it; the host's atexit check finds no tier
    # work in flight, the status and output are the untiered run's.
    for site in "return:20000" "set:20000 set 3" "now:20000 now 4" "crash:20000 crash"; do
        name=${site%%:*}; sargs=${site#*:}
        # shellcheck disable=SC2086
        run "te-$name-off" notier "$R" -O0 "$TIEREXIT" -- $sargs
        # shellcheck disable=SC2086
        run "te-$name" tt env ECO_RUN_TIER_TEST_HOLD=lower ECO_RUN_UNIT_LOG="$WORK/tlog/te-$name" "$TT" -O0 --tier=on "$TIEREXIT" -- $sargs
        ok=1; why=
        [ "$(st "te-$name")" = "$(st "te-$name-off")" ] || { ok=0; why="$why status $(st "te-$name") vs $(st "te-$name-off")"; }
        [ "$(filt_out "$WORK/te-$name.out")" = "$(filt_out "$WORK/te-$name-off.out")" ] || { ok=0; why="$why stdout"; }
        grep -q 'tier test:' "$WORK/te-$name.err" && { ok=0; why="$why $(grep 'tier test:' "$WORK/te-$name.err" | head -1)"; }
        if [ "$name" != crash ]; then
            # the held jobs were cancelled, none was published
            grep -q ',tier,.*,cancelled$' "$WORK/tlog/te-$name.events.csv" || { ok=0; why="$why no-cancelled-row"; }
            grep -q ',tier,.*,hot$' "$WORK/tlog/te-$name.events.csv" && { ok=0; why="$why hot-row"; }
        fi
        result "tier-exit-$name" $ok "failed:$why"
    done
    # The control: with the engine's exit skipped, the checker does find the held job.
    run te-control tt env ECO_RUN_TIER_TEST_HOLD=lower-no-finish "$TT" -O0 --tier=on "$TIEREXIT" -- 20000
    ok=1
    [ "$(st te-control)" = 125 ] || ok=0
    has_line te-control 'eco-run: tier test: tier work in flight at exit' || ok=0
    result tier-exit-control $ok "status $(st te-control), $(filt_err "$WORK/te-control.err" | tail -1)"
    # A bad test variable is an error of the test host.
    run te-bad notier env ECO_RUN_TIER_TEST_SYNC=1 "$TT" -O0 --tier=on "$M/exit_code.mlir"
    ok=1
    [ "$(st te-bad)" = 125 ] || ok=0
    has_line te-bad 'eco-run: ECO_RUN_TIER_TEST_SYNC needs forced mode (ECO_RUN_TIER_HOT_MS=0)' || ok=0
    result tier-test-env $ok "status $(st te-bad), $(filt_err "$WORK/te-bad.err" | head -1)"
    # The sampler (SYS_014), a test-host choice since the default detector counts: its load line
    # with theta, its exit line, and its hot.csv. In the storm leg the storm hook owns signal 61,
    # the sampler refuses to start and the run goes on untiered with reason `timer`.
    run tsm-sample notier env ECO_RUN_TIER_TEST_DETECT=sample ECO_RUN_UNIT_LOG="$WORK/tlog/sample" \
        "$TT" -O0 --tier=on --verbose "$CHURN"
    ok=1; why=
    [ "$(st tsm-sample)" = 0 ] || { ok=0; why="$why status $(st tsm-sample)"; }
    [ "$(filt_out "$WORK/tts-off.out")" = "$(filt_out "$WORK/tsm-sample.out")" ] || { ok=0; why="$why stdout"; }
    grep -Eqx "eco-run: tier: on \\(to -O2, [12] threads, hot 10 ms, swap $TSW\\)" "$WORK/tsm-sample.err" || { ok=0; why="$why on-line"; }
    if [ $STORM = 1 ]; then
        has_line tsm-sample 'eco-run: tier: off (timer)' || { ok=0; why="$why storm-off"; }
        has_line tsm-sample 'eco-run: tier: sample source: signal 61 has another handler' || { ok=0; why="$why storm-detail"; }
        grep -q '^eco-run: tier: [0-9]* samples' "$WORK/tsm-sample.err" && { ok=0; why="$why storm-samples"; }
        [ ! -e "$WORK/tlog/sample.hot.csv" ] || { ok=0; why="$why hot-csv-under-storm"; }
    else
        grep -Eq '^eco-run: tier: [0-9]+ samples, [0-9]+\.[0-9]+ s sampled CPU, [0-9]+ units over 10 ms, [0-9]+ dropped$' \
            "$WORK/tsm-sample.err" || { ok=0; why="$why exit-line"; }
        grep -q '^eco-run: tier: off' "$WORK/tsm-sample.err" && { ok=0; why="$why off-line"; }
        first=$(head -1 "$WORK/tlog/sample.hot.csv" 2>/dev/null || true)
        echo "$first" | grep -Eq \
            '^# eco-run hot samples v1 period_ns=[1-9][0-9]* samples=[0-9]+ weight=[0-9]+ dropped=0 stray=0 overlaps=0 log_full=0 host_s=[0-9.]+ engine_s=[0-9.]+ theta_ms=10 tier1_s=[0-9.]+$' \
            || { ok=0; why="$why first-line '$first'"; }
        [ "$(sed -n 2p "$WORK/tlog/sample.hot.csv" 2>/dev/null || true)" = 'unit,samples,cpu_s,state,over_s' ] || { ok=0; why="$why header"; }
        awk -F, 'NR > 2 && !($1 ~ /^[0-9]+$/ && $2 ~ /^[0-9]+$/ && $3 ~ /^[0-9]+\.[0-9]+$/ &&
                             $4 ~ /^(ineligible|cold|queued|lowering|linking|hot|abandoned|cancelled)$/ &&
                             ($5 ~ /^[0-9]+\.[0-9]+$/ || $5 == "") && !($4 == "cold" && $5 != "")) { bad = 1 }
                 END { exit bad }' "$WORK/tlog/sample.hot.csv" 2>/dev/null || { ok=0; why="$why rows"; }
        head -1 "$WORK/tlog/sample.events.csv" | grep -Eq ' tier=on tier_hot_ms=10 tier_level=2 tier_threads=[12] tier_eligible=[0-9]+( tier_swap=[a-z-]+)?$' || { ok=0; why="$why events-head"; }
    fi
    result tier-detect-sample $ok "failed:$why; $(tier_lines tsm-sample | tr '\n' ';')"
    # Either detector (CGEN_108, `both`): the sampler and the counters together. With threshold
    # 1 and a drain every entered unit that may tier has a verdict by its count at the latest in
    # the final round, the unit log's hot.csv has both sources' columns and says which source
    # gave each verdict, and the output is the untiered run's. In the storm leg the sampler
    # cannot start and the run goes on with counting alone.
    run ttb-both notier env ECO_RUN_TIER_TEST_DETECT=both ECO_RUN_TIER_TEST_HOT_CALLS=1 ECO_RUN_TIER_TEST_DRAIN=1 \
        ECO_RUN_UNIT_LOG="$WORK/tlog/both" "$TT" -O0 --tier=on --verbose "$CHURN"
    ok=1; why=
    [ "$(st ttb-both)" = 0 ] || { ok=0; why="$why status $(st ttb-both)"; }
    [ "$(filt_out "$WORK/tts-off.out")" = "$(filt_out "$WORK/ttb-both.out")" ] || { ok=0; why="$why stdout"; }
    grep -Eqx "eco-run: tier: on \\(to -O2, [12] threads, both, hot 10 ms or 1 calls, swap $TSW\\)" "$WORK/ttb-both.err" || { ok=0; why="$why on-line"; }
    grep -Eq '^eco-run: tier: both: [1-9][0-9]* units over \([0-9]+ by 10 ms sampled, [1-9][0-9]* by 1 calls\), [0-9]+ samples, ' \
        "$WORK/ttb-both.err" || { ok=0; why="$why exit-line"; }
    grep -q '^eco-run: tier test:' "$WORK/ttb-both.err" && { ok=0; why="$why check-line"; }
    head -1 "$WORK/tlog/both.events.csv" 2>/dev/null | grep -Eq ' tier_detect=both tier_hot_calls=1( tier_swap=[a-z-]+)?$' || { ok=0; why="$why events-head"; }
    head -1 "$WORK/tlog/both.hot.csv" 2>/dev/null | grep -Eq ' detect=both hot_calls=1 counted=[1-9][0-9]* scans=[1-9][0-9]* sampling=(on|off) by_sample=[0-9]+ by_count=[1-9][0-9]*$' \
        || { ok=0; why="$why hot-head"; }
    [ "$(sed -n 2p "$WORK/tlog/both.hot.csv" 2>/dev/null)" = 'unit,samples,cpu_s,state,over_s,calls,by' ] || { ok=0; why="$why hot-columns"; }
    # every row has seven cells, and a row has a source exactly when it has a verdict time
    awk -F, 'NR > 2 && (NF != 7 || ($5 == "") != ($7 == "") || ($7 != "" && $7 != "sample" && $7 != "count")) { bad = 1 } END { exit bad }' \
        "$WORK/tlog/both.hot.csv" 2>/dev/null || { ok=0; why="$why hot-rows"; }
    grep -q ',count$' "$WORK/tlog/both.hot.csv" 2>/dev/null || { ok=0; why="$why no-count-verdict"; }
    if [ $STORM = 1 ]; then
        has_line ttb-both 'eco-run: tier: sampling off (signal 61 has another handler), counting alone' || { ok=0; why="$why storm-line"; }
        head -1 "$WORK/tlog/both.hot.csv" 2>/dev/null | grep -q ' sampling=off ' || { ok=0; why="$why storm-pair"; }
    else
        grep -q '^eco-run: tier: sampling off' "$WORK/ttb-both.err" && { ok=0; why="$why sampling-off"; }
        head -1 "$WORK/tlog/both.hot.csv" 2>/dev/null | grep -q ' sampling=on ' || { ok=0; why="$why sampling-pair"; }
    fi
    result tier-detect-both $ok "failed:$why; $(tier_lines ttb-both | tr '\n' ';')"
elif [ $LAZY = 1 ] && [ -n "$TIERTEST" ]; then
    for c in tier-sync-ran tier-unit-log tier-exit-return tier-exit-set tier-exit-now tier-exit-crash tier-exit-control tier-test-env tier-detect-sample tier-detect-both; do
        result $c 0 "GcChurnRun or TierExitRun did not compile"
    done
else
    skip tier-test-host-cases "no eco-run-tiertest (ECO_RUN_TIERTEST) or not lazy"
fi

fi   # not a forced tiering leg

# ========== Elm programs ==========

# hello_ok <tag>: status 0, stdout the hello line, nothing of eco-run's own on stderr
hello_ok() {
    [ "$(st $1)" = 0 ] && [ "$(filt_out "$WORK/$1.out")" = 'Hello from eco-run' ] && [ -z "$(filt_err "$WORK/$1.err")" ]
}
if have "$HELLO"; then
    run hello-O0 "$R" -O0 "$HELLO"
    result hello-O0 "$(hello_ok hello-O0 && echo 1 || echo 0)" "status $(st hello-O0), $(filt_err "$WORK/hello-O0.err" | head -1)"
    run hello-O2 "$R" $LV "$HELLO"
    result hello-O2 "$(hello_ok hello-O2 && echo 1 || echo 0)" "status $(st hello-O2), $(filt_err "$WORK/hello-O2.err" | head -1)"
    run hello-eager "$R" $LV --eager "$HELLO"
    result hello-eager "$(hello_ok hello-eager && echo 1 || echo 0)" "status $(st hello-eager)"
    run hello-one-thread "$R" $LV --jit-threads=1 "$HELLO"
    result hello-one-thread "$(hello_ok hello-one-thread && echo 1 || echo 0)" "status $(st hello-one-thread)"
    run hs1 "$R" $LV --speculate=plan --jit-threads=4 "$HELLO"
    run hs2 "$R" $LV --speculate=off --jit-threads=4 "$HELLO"
    run hs3 env ECO_JIT_UNIT_MAX_OPS=0 "$R" $LV --speculate=plan --jit-threads=4 "$HELLO"
    result hello-speculate "$(hello_ok hs1 && hello_ok hs2 && hello_ok hs3 && echo 1 || echo 0)" \
        "statuses $(st hs1) $(st hs2) $(st hs3)"
    if have "$WORK/HelloRun.exe"; then
        run hello-native "$WORK/HelloRun.exe"
        run hello-jit "$R" $LV "$HELLO"
        ok=0
        if [ "$(st hello-native)" = "$(st hello-jit)" ] \
            && [ "$(filt_out "$WORK/hello-native.out")" = "$(filt_out "$WORK/hello-jit.out")" ] \
            && [ "$(filt_err "$WORK/hello-native.err")" = "$(filt_err "$WORK/hello-jit.err")" ]; then ok=1; fi
        result hello-parity $ok "statuses $(st hello-native) $(st hello-jit)"
    else
        result hello-parity 0 "HelloRun.exe was not built"
    fi
else
    for c in hello-O0 hello-O2 hello-eager hello-one-thread hello-speculate hello-parity; do
        result $c 0 "HelloRun did not compile"
    done
fi

if have "$ARGS"; then
    run args "$R" --program-name=myprog "$ARGS" -- a "" "two words" -- --verbose -O0
    printf '%s\n' '[myprog]' '[a]' '[]' '[two words]' '[--]' '[--verbose]' '[-O0]' > "$WORK/args.exp"
    filt_out "$WORK/args.out" > "$WORK/args.got"
    result args "$([ "$(st args)" = 0 ] && cmp -s "$WORK/args.exp" "$WORK/args.got" && echo 1 || echo 0)" \
        "status $(st args), got $(tr '\n' ' ' < "$WORK/args.got")"
    run args-default-name "$R" $LV "$ARGS" -- x
    result args-default-name "$([ "$(filt_out "$WORK/args-default-name.out" | head -1)" = '[ArgsRun]' ] && echo 1 || echo 0)" \
        "first line '$(filt_out "$WORK/args-default-name.out" | head -1)'"
    if have "$WORK/ArgsRun.exe"; then
        run args-jit "$R" $LV --program-name="$WORK/ArgsRun.exe" "$ARGS" -- a b
        run args-native "$WORK/ArgsRun.exe" a b
        result args-parity "$([ "$(filt_out "$WORK/args-jit.out")" = "$(filt_out "$WORK/args-native.out")" ] && echo 1 || echo 0)" \
            "eco-run '$(filt_out "$WORK/args-jit.out" | tr '\n' ' ')' native '$(filt_out "$WORK/args-native.out" | tr '\n' ' ')'"
    else
        result args-parity 0 "ArgsRun.exe was not built"
    fi
else
    for c in args args-default-name args-parity; do result $c 0 "ArgsRun did not compile"; done
fi

if have "$WORK/ArgsTest.mlir"; then
    run args-test "$R" $LV "$WORK/ArgsTest.mlir" -- a b
    cat "$WORK/args-test.out" "$WORK/args-test.err" > "$WORK/args-test.all"
    result args-test "$([ "$(st args-test)" = 0 ] && check_lines "$WORK/proj/src/ArgsTest.elm" "$WORK/args-test.all" && echo 1 || echo 0)" \
        "status $(st args-test)"
else
    result args-test 0 "ArgsTest did not compile"
fi

if have "$EXITP"; then
    run exit-set "$R" $LV "$EXITP" -- set 3
    result exit-set "$([ "$(st exit-set)" = 3 ] && [ "$(filt_out "$WORK/exit-set.out")" = exiting ] && echo 1 || echo 0)" "status $(st exit-set)"
    run exit-now "$R" $LV "$EXITP" -- now 4
    result exit-now "$([ "$(st exit-now)" = 4 ] && [ "$(filt_out "$WORK/exit-now.out")" = exiting ] && echo 1 || echo 0)" "status $(st exit-now)"
    F=$(ready exit-now-125)
    run exit-now-125 "$R" $LV --ready-file="$F" "$EXITP" -- now 125
    result exit-now-125 "$([ "$(st exit-now-125)" = 125 ] && is_ready "$F" && echo 1 || echo 0)" "status $(st exit-now-125)"
    run exit-now-speculate t0 env ECO_LOWERING_STATS_CSV="$WORK/x.csv" "$R" $LV --report-lowering --speculate=plan --jit-threads=4 "$EXITP" -- now 4
    ok=0
    if [ "$(st exit-now-speculate)" = 4 ] && [ "$(filt_out "$WORK/exit-now-speculate.out")" = exiting ] \
        && [ "$(grep -c '=== eco-run lowering stats ===' "$WORK/exit-now-speculate.err")" = 1 ]; then
        ok=1
        if [ $LAZY = 1 ] && [ "$(csv_calls "$WORK/x.csv" 'eco-run: speculation')" != 1 ]; then ok=0; fi
    fi
    result exit-now-speculate $ok "status $(st exit-now-speculate), speculation calls '$(csv_calls "$WORK/x.csv" 'eco-run: speculation' 2>/dev/null || true)'"
    if have "$WORK/ExitRun.exe"; then
        run exit-set-native "$WORK/ExitRun.exe" set 3
        run exit-now-native "$WORK/ExitRun.exe" now 4
        ok=0
        if [ "$(st exit-set-native)" = "$(st exit-set)" ] && [ "$(st exit-now-native)" = "$(st exit-now)" ] \
            && [ "$(filt_out "$WORK/exit-set-native.out")" = "$(filt_out "$WORK/exit-set.out")" ] \
            && [ "$(filt_out "$WORK/exit-now-native.out")" = "$(filt_out "$WORK/exit-now.out")" ]; then ok=1; fi
        result exit-parity $ok "native $(st exit-set-native) $(st exit-now-native), eco-run $(st exit-set) $(st exit-now)"
    else
        result exit-parity 0 "ExitRun.exe was not built"
    fi
else
    for c in exit-set exit-now exit-now-125 exit-now-speculate exit-parity; do result $c 0 "ExitRun did not compile"; done
fi

# Deep recursion: bisect the native overflow depth D in log space, then run eco-run at D/2 (about
# 32 MiB of the 64 MiB program thread), lazy and eager, and both at 2D.
if have "$DEEP" "$WORK/DeepRecursionRun.exe"; then
    lo=1000; hi=268435456; ok=1
    while [ $hi -gt $((lo * 5 / 4)) ]; do
        mid=$(awk -v a=$lo -v b=$hi 'BEGIN { printf "%d", sqrt(a * b) }')
        rc=0; "$WORK/DeepRecursionRun.exe" $mid > /dev/null 2>&1 || rc=$?
        if [ $rc = 0 ]; then lo=$mid
        elif [ $rc -gt 128 ]; then hi=$mid
        else ok=0; echo "deep-recursion: native status $rc at depth $mid"; break
        fi
    done
    D=$lo
    if [ $ok = 1 ] && { [ $D = 1000 ] || [ $hi = 268435456 ]; }; then ok=0; fi
    echo "deep-recursion: native overflow depth $D, about $((67108864 / D)) bytes per frame"
    half=$((D / 2))
    run deep-native "$WORK/DeepRecursionRun.exe" $half
    run deep-lazy "$R" $LV "$DEEP" -- $half
    run deep-eager "$R" $LV --eager "$DEEP" -- $half
    if [ $ok = 1 ] && [ "$(st deep-lazy)" = 0 ] && [ "$(st deep-eager)" = 0 ] \
        && [ "$(filt_out "$WORK/deep-lazy.out")" = "$(filt_out "$WORK/deep-native.out")" ] \
        && [ "$(filt_out "$WORK/deep-eager.out")" = "$(filt_out "$WORK/deep-native.out")" ]; then ok=1; else ok=0; fi
    result deep-recursion $ok "D $D, statuses native $(st deep-native) lazy $(st deep-lazy) eager $(st deep-eager)"
    run over-jit "$R" $LV "$DEEP" -- $((2 * D))
    run over-native "$WORK/DeepRecursionRun.exe" $((2 * D))
    result stack-overflow-parity "$([ "$(st over-jit)" -gt 128 ] && [ "$(st over-jit)" = "$(st over-native)" ] && echo 1 || echo 0)" \
        "statuses eco-run $(st over-jit) native $(st over-native)"
else
    result deep-recursion 0 "DeepRecursionRun did not compile or lower"
    result stack-overflow-parity 0 "DeepRecursionRun did not compile or lower"
fi

# A small nursery: collections while JIT frames are live, lazy, eager, one thread, speculating.
NURSERY="$ROOT/test/eco-run/small-nursery.json"
if have "$CHURN"; then
    ok=1; seen=
    for t in gc1 gc2 gc3; do
        case $t in
            gc1) run $t env ECO_HEAP_CONFIG="$NURSERY" "$R" $LV "$CHURN" ;;
            gc2) run $t env ECO_HEAP_CONFIG="$NURSERY" "$R" $LV --eager "$CHURN" ;;
            gc3) run $t env ECO_HEAP_CONFIG="$NURSERY" "$R" $LV --jit-threads=1 "$CHURN" ;;
        esac
        seen="$seen $(st $t)"
        [ "$(st $t)" = 0 ] || ok=0
        if [ "$STATS" = 1 ]; then
            minors=$(awk '/Minor GC cycles:/ { print $4; exit }' "$WORK/$t.out")
            seen="$seen/minor=${minors:-none}"
            [ -n "$minors" ] && [ "$minors" -gt 0 ] || ok=0
        fi
    done
    result gc-small-nursery $ok "statuses$seen"
    if have "$WORK/GcChurnRun.exe"; then
        run gc-native env ECO_HEAP_CONFIG="$NURSERY" "$WORK/GcChurnRun.exe"
        result gc-small-nursery-parity "$([ "$(st gc-native)" = "$(st gc1)" ] && [ "$(filt_out "$WORK/gc-native.out")" = "$(filt_out "$WORK/gc1.out")" ] && echo 1 || echo 0)" \
            "statuses native $(st gc-native) eco-run $(st gc1)"
        run gc-spec env ECO_HEAP_CONFIG="$NURSERY" "$R" $LV --speculate=plan --jit-threads=4 "$CHURN"
        result gc-small-nursery-speculate "$([ "$(st gc-spec)" = 0 ] && [ "$(filt_out "$WORK/gc-native.out")" = "$(filt_out "$WORK/gc-spec.out")" ] && echo 1 || echo 0)" \
            "status $(st gc-spec)"
    else
        result gc-small-nursery-parity 0 "GcChurnRun.exe was not built"
        result gc-small-nursery-speculate 0 "GcChurnRun.exe was not built"
    fi
else
    for c in gc-small-nursery gc-small-nursery-parity gc-small-nursery-speculate; do result $c 0 "GcChurnRun did not compile"; done
fi

# A closed pipe: SIGPIPE is ignored (initProgramProcess), so a write fails with EPIPE, as in the
# native executable.
if have "$PIPE" "$WORK/PipeRun.exe"; then
    { rc=0; "$R" $LV "$PIPE" 2> /dev/null || rc=$?; echo $rc > "$WORK/pj.rc"; } | head -c 0
    { rc=0; "$WORK/PipeRun.exe" 2> /dev/null || rc=$?; echo $rc > "$WORK/pn.rc"; } | head -c 0
    pj=$(cat "$WORK/pj.rc"); pn=$(cat "$WORK/pn.rc")
    result pipe-closed "$([ "$pj" = "$pn" ] && [ "$pj" != 141 ] && echo 1 || echo 0)" "statuses eco-run $pj native $pn"
else
    result pipe-closed 0 "PipeRun did not compile or lower"
fi

# ========== Heap configuration, input deletion ==========

if have "$HELLO"; then
    F=$(ready bad-heap-config)
    run bad-heap-config env ECO_GC_THREAD=9 "$R" $LV --ready-file="$F" "$HELLO"
    result bad-heap-config "$([ "$(st bad-heap-config)" = 125 ] && grep -q '^eco-run: invalid heap configuration' "$WORK/bad-heap-config.err" \
        && ! is_ready "$F" && [ ! -s "$WORK/bad-heap-config.out" ] && echo 1 || echo 0)" "status $(st bad-heap-config)"

    cp "$HELLO" "$WORK/del.mlir"
    run delete-input env ECO_LOWERING_STATS_CSV="$WORK/del.csv" "$R" $LV --report-lowering --delete-input "$WORK/del.mlir"
    ok=0
    if [ "$(st delete-input)" = 0 ] && [ "$(filt_out "$WORK/delete-input.out")" = 'Hello from eco-run' ] && [ ! -e "$WORK/del.mlir" ]; then
        ok=1
        if [ $LAZY = 1 ]; then
            n=$(csv_calls "$WORK/del.csv" 'eco-run: units lowered after main')
            [ -n "$n" ] && [ "$n" -ge 1 ] || ok=0
        fi
    fi
    result delete-input $ok "status $(st delete-input), units lowered after main '$(csv_calls "$WORK/del.csv" 'eco-run: units lowered after main' 2>/dev/null || true)'"
else
    result bad-heap-config 0 "HelloRun did not compile"
    result delete-input 0 "HelloRun did not compile"
fi
cp "$M/invalid_syntax.mlir" "$WORK/bad.mlir"
run delete-input-after-read "$R" $LV --delete-input "$WORK/bad.mlir"
result delete-input-after-read "$([ "$(st delete-input-after-read)" = 125 ] && [ ! -e "$WORK/bad.mlir" ] && echo 1 || echo 0)" \
    "status $(st delete-input-after-read)"

# ========== The lowering report at exit ==========

# The 26 "eco-run: " rows (01's sixteen, 06's five, tiering 05's two, tiering 06's three), no more
# and no fewer.
cat > "$WORK/report-rows.exp" <<'EOF'
eco-run: tier-up units
eco-run: tier-up units abandoned
eco-run: tier exit wait
eco-run: compile threads
eco-run: functions
eco-run: functions lowered after main
eco-run: functions lowered before main
eco-run: lazy
eco-run: lazy pauses
eco-run: lazy pauses before main
eco-run: longest lazy pause
eco-run: ops
eco-run: ops lowered after main
eco-run: ops lowered before main
eco-run: process start to exit report
eco-run: process start to guest main
eco-run: speculation
eco-run: speculation exit wait
eco-run: speculative units lowered
eco-run: speculative units unused
eco-run: speculative units used
eco-run: tier samples
eco-run: tiering
eco-run: units
eco-run: units lowered after main
eco-run: units lowered before main
EOF
title_count() { grep -c '=== eco-run lowering stats ===' "$WORK/$1.err" || true; }
if have "$HELLO"; then
    run report-lowering env ECO_LOWERING_STATS_CSV="$WORK/r.csv" "$R" $LV --report-lowering "$HELLO"
    ok=1; why=
    [ "$(st report-lowering)" = 0 ] || { ok=0; why="$why status"; }
    [ "$(title_count report-lowering)" = 1 ] || { ok=0; why="$why title"; }
    for w in 'MLIR parse + verify' 'MLIR lowering pipeline' 'JIT link + load' 'Runtime start' \
             'eco-run: process start to guest main' 'eco-run: units lowered after main' 'eco-run: lazy pauses'; do
        grep -qF "$w" "$WORK/report-lowering.err" || { ok=0; why="$why '$w'"; }
    done
    [ "$(filt_out "$WORK/report-lowering.out")" = 'Hello from eco-run' ] || { ok=0; why="$why stdout"; }
    grep -q '^phase,eco-run: process start to guest main,' "$WORK/r.csv" || { ok=0; why="$why csv-main"; }
    grep -q '^phase,eco-run: units,' "$WORK/r.csv" || { ok=0; why="$why csv-units"; }
    awk -F, '$1 == "phase" && $2 ~ /^eco-run: / { print $2 }' "$WORK/r.csv" | LC_ALL=C sort > "$WORK/report-rows.got"
    LC_ALL=C sort "$WORK/report-rows.exp" | cmp -s - "$WORK/report-rows.got" || { ok=0; why="$why rows"; }
    if [ $LAZY = 1 ]; then
        b=$(csv_calls "$WORK/r.csv" 'eco-run: units lowered before main'); u=$(csv_calls "$WORK/r.csv" 'eco-run: units')
        [ -n "$b" ] && [ -n "$u" ] && [ "$b" -lt "$u" ] || { ok=0; why="$why before=$b units=$u"; }
        [ "$(csv_calls "$WORK/r.csv" 'eco-run: lazy')" = 1 ] || { ok=0; why="$why lazy"; }
    fi
    result report-lowering $ok "failed:$why"

    run report-lowering-eager env ECO_LOWERING_STATS_CSV="$WORK/e.csv" "$R" $LV --eager --report-lowering "$HELLO"
    ok=1; why=
    [ "$(st report-lowering-eager)" = 0 ] || { ok=0; why="$why status"; }
    for row in 'eco-run: units lowered after main' 'eco-run: lazy pauses' 'eco-run: lazy' 'eco-run: speculation' \
               'eco-run: speculative units lowered'; do
        [ "$(csv_calls "$WORK/e.csv" "$row")" = 0 ] || { ok=0; why="$why '$row'=$(csv_calls "$WORK/e.csv" "$row")"; }
    done
    [ "$(csv_calls "$WORK/e.csv" 'eco-run: units lowered before main')" = "$(csv_calls "$WORK/e.csv" 'eco-run: units')" ] \
        || { ok=0; why="$why before!=units"; }
    result report-lowering-eager $ok "failed:$why"

    # The start-up rows (plans/eco-run-tiering-12-lazy-cached-startup.md, S0): names only. A run
    # with every condition of the conditional rows on: tiered (--optimize: count-loops, lazy loop
    # swapping), the unit log, a fresh cache directory, JITLink's data slices (the default). The
    # cache rows are asked for only when the cache opened (the --verbose line says so).
    rm -rf "$WORK/srows-cache"
    run report-startup-rows env ECO_LOWERING_STATS_CSV="$WORK/srows.csv" ECO_RUN_UNIT_LOG="$WORK/srows-u" \
        "$R" --optimize --verbose --report-lowering --cache-dir="$WORK/srows-cache" "$HELLO"
    ok=1; why=
    [ "$(st report-startup-rows)" = 0 ] || { ok=0; why="$why status"; }
    srows='start: before parse|  start: read input|  start: parse|  start: verify|start: open cache|start: JIT create|start: runtime symbols|start: external-name check|start: engine create|  start: split facts (base)|  start: engine tables|start: stub block|start: stub symbols|start: stub announce|start: data unit|start: start-up units'
    if [ $LAZY = 1 ]; then
        srows="$srows|start: unit log tables|  data: slice modules|  data: lower slices|  data: link"
        if grep -q '^eco-run: tier: on' "$WORK/report-startup-rows.err"; then
            # The counter symbols are defined lazily since tiering 12 (B2): no row.
            srows="$srows|start: counter page|start: swap page|  start: swap symbols"
        fi
        if grep -q '^eco-run: cache: dir ' "$WORK/report-startup-rows.err"; then
            srows="$srows|  data: cache"
        fi
    fi
    oldifs=$IFS; IFS='|'
    for w in $srows; do
        [ -n "$(csv_calls "$WORK/srows.csv" "$w")" ] || { ok=0; why="$why '$w'"; }
    done
    IFS=$oldifs
    [ "$(filt_out "$WORK/report-startup-rows.out")" = 'Hello from eco-run' ] || { ok=0; why="$why stdout"; }
    result report-startup-rows $ok "failed:$why"
    rm -rf "$WORK/srows-cache"

    run report-lowering-env env ECO_RUN_REPORT_LOWERING=1 "$R" $LV "$HELLO"
    result report-lowering-env "$([ "$(st report-lowering-env)" = 0 ] && [ "$(title_count report-lowering-env)" = 1 ] && echo 1 || echo 0)" \
        "status $(st report-lowering-env), titles $(title_count report-lowering-env)"
else
    for c in report-lowering report-lowering-eager report-lowering-env; do result $c 0 "HelloRun did not compile"; done
fi
if have "$EXITP"; then
    run report-lowering-exit "$R" $LV --report-lowering "$EXITP" -- now 4
    result report-lowering-exit "$([ "$(st report-lowering-exit)" = 4 ] && [ "$(title_count report-lowering-exit)" = 1 ] && echo 1 || echo 0)" \
        "status $(st report-lowering-exit), titles $(title_count report-lowering-exit)"
else
    result report-lowering-exit 0 "ExitRun did not compile"
fi
run report-lowering-early-failure "$R" $LV --report-lowering "$M/invalid_syntax.mlir"
result report-lowering-early-failure "$([ "$(st report-lowering-early-failure)" = 125 ] && [ "$(title_count report-lowering-early-failure)" = 0 ] && echo 1 || echo 0)" \
    "status $(st report-lowering-early-failure)"

# ========== Verbose and quiet ==========

if have "$HELLO"; then
    run verbose "$R" $LV --verbose "$HELLO"
    ok=1; why=
    [ "$(st verbose)" = 0 ] || { ok=0; why="$why status"; }
    for p in 'eco-run: preparing' 'eco-run: lazy: ' 'eco-run: prepared' 'eco-run: speculate: ' \
             'eco-run: JIT linker: ' 'eco-run: guest main after' 'eco-run: lowered '; do
        grep -q "^$p" "$WORK/verbose.err" || { ok=0; why="$why '$p'"; }
    done
    grep -q '^eco-run: JIT session error' "$WORK/verbose.err" && { ok=0; why="$why session-error"; }
    result verbose $ok "failed:$why"
    run quiet "$R" $LV "$HELLO"
    result quiet "$([ "$(st quiet)" = 0 ] && [ -z "$(filt_err "$WORK/quiet.err")" ] && echo 1 || echo 0)" \
        "status $(st quiet), stderr '$(filt_err "$WORK/quiet.err" | head -1)'"
else
    result verbose 0 "HelloRun did not compile"
    result quiet 0 "HelloRun did not compile"
fi

# ========== A kernel eco itself does not link (03 H4) ==========

if have "$WORK/HttpServerMethodsTest.mlir"; then
    PORT=$(python3 -c 'import socket; s = socket.socket(); s.bind(("127.0.0.1", 0)); print(s.getsockname()[1])')
    run http-server-kernel env ECO_TEST_PORT="$PORT" "$R" $LV "$WORK/HttpServerMethodsTest.mlir"
    cat "$WORK/http-server-kernel.out" "$WORK/http-server-kernel.err" > "$WORK/http-server-kernel.all"
    result http-server-kernel "$([ "$(st http-server-kernel)" = 0 ] \
        && check_lines "$WORK/proj/src/HttpServerMethodsTest.elm" "$WORK/http-server-kernel.all" && echo 1 || echo 0)" \
        "status $(st http-server-kernel)"
else
    result http-server-kernel 0 "HttpServerMethodsTest did not compile"
fi

# ========== Tooling (plans/eco-run-jit-15-tooling-and-release.md) ==========

OS=$(uname -s)
# the status a SIGSEGV ends a process with here
segv_ok() { if [ "$OS" = Linux ]; then [ "$1" = 139 ]; else [ "$1" -gt 128 ]; fi; }
run linker-probe "$R" $LV --verbose "$M/exit_code.mlir"
if grep -q '^eco-run: JIT linker: jitlink' "$WORK/linker-probe.err"; then JITLINK=1; else JITLINK=0; fi
if command -v gdb > /dev/null 2>&1; then GDB=1; else GDB=0; fi
UMIN=0
LOWER_FN=eco::lowerUnitModule
# the condition "this compile thread lowers speculatively" (06's LowerReason::Speculative = 3),
# read from the thread_local itself: calling a function from a breakpoint condition is not
# reliable in a multi-threaded inferior
SPEC_COND="(int)'eco::jit::(anonymous namespace)::tlLoweringReason' == 3"
# run_pid <tag> <command>...: as run, with the command's own pid in $pid (env execs the program)
run_pid() { tag=$1; shift; "$@" > "$WORK/$tag.out" 2> "$WORK/$tag.err" & pid=$!
    rc=0; wait $pid || rc=$?; echo $rc > "$WORK/$tag.rc"; }
# skip <name> <why>
# first_err <tag>: the first stderr line that is not a [gc-stats] line
first_err() { filt_err "$WORK/$1.err" | head -1; }
# in_order <file> <pattern>...: each pattern matches a line after the previous one's
in_order() { f=$1; shift; awk -v pats="$(printf '%s\n' "$@")" 'BEGIN { n = split(pats, p, "\n") }
    i < n && $0 ~ p[i + 1] { i++ } END { exit !(i == n) }' "$f"; }
# gdb stops at a real-time signal unless told otherwise. The tiering sampler signals the program
# thread with signal 61 (SYS_013), and so does the signal storm test hook, so every gdb run below
# passes that signal on without stopping.
GDB_SAMPLE='handle SIG61 nostop noprint pass'
NOTIER='set environment ECO_RUN_TIER=off'   # a gdb command: the run under it does not tier
# gdb_crash <tag> <gdb commands...> -- <command>: runs the command under gdb, which delivers
# SIGSEGV when it stops and passes on the signal the report re-raises (it must not stop at it)
gdb_crash() { tag=$1; shift; set -- -q -batch -ex "$GDB_SAMPLE" "$@"; rc=0
    timeout 300 gdb "$@" > "$WORK/$tag.out" 2>&1 < /dev/null || rc=$?; echo $rc > "$WORK/$tag.rc"; }
gdb_terminated() { grep -q 'Program terminated with signal SIGSEGV' "$WORK/$1.out"; }
CN="$M/crash_null.mlir"

if [ "$OS" = Linux ] || [ "$OS" = Darwin ]; then
    run_pid perf-map env ECO_RUN_PERF_MAP=1 "$R" $LV "$M/exit_code.mlir"
    PM="/tmp/perf-$pid.map"
    ok=0
    if [ "$(st perf-map)" = 37 ] && [ -f "$PM" ] && grep -qE '^[0-9a-f]+ [0-9a-f]+ eco_main$' "$PM" \
        && grep -qE ' __eco_body\.eco_main$' "$PM" && ! grep -qvE '^[0-9a-f]+ [0-9a-f]+ .+$' "$PM"; then ok=1; fi
    result perf-map $ok "status $(st perf-map), map $( [ -f "$PM" ] && wc -l < "$PM" || echo missing)"
    rm -f "$PM"
    run_pid perf-map-off "$R" $LV "$M/exit_code.mlir"
    result perf-map-off "$([ "$(st perf-map-off)" = 37 ] && [ ! -e "/tmp/perf-$pid.map" ] && echo 1 || echo 0)" \
        "status $(st perf-map-off)"
    rm -f "/tmp/perf-$pid.map"
    # Review round 2026-12-17, R6: a name planted in /tmp (here a symlink to a file of the same
    # user's) is never followed or written through; the run warns once and goes on. The pid is
    # known in advance because exec keeps it.
    printf 'victim\n' > "$WORK/victim"
    run_pid perf-map-symlink sh -c 'ln -sf "$1" "/tmp/perf-$$.map"; exec env ECO_RUN_PERF_MAP=1 "$2" -O2 "$3"' \
        sh "$WORK/victim" "$R" "$M/exit_code.mlir"
    result perf-map-symlink "$([ "$(st perf-map-symlink)" = 37 ] && printf 'victim\n' | cmp -s - "$WORK/victim" \
        && [ "$(grep -c "^eco-run: warning: cannot write /tmp/perf-$pid.map: " "$WORK/perf-map-symlink.err")" = 1 ] \
        && echo 1 || echo 0)" "status $(st perf-map-symlink), victim '$(head -c 40 "$WORK/victim" | tr '\n' '|')', $(first_err perf-map-symlink)"
    rm -f "/tmp/perf-$pid.map"
    # R7: under RLIMIT_FSIZE the perf map stops growing with one warning; SIGXFSZ does not end the
    # run (dash counts `ulimit -f` in 512-byte blocks: 4 KiB; the guest's stdout is not a file).
    run_pid perf-map-fsize sh -c 'ulimit -f 8; exec env ECO_RUN_PERF_MAP=1 "$1" -O0 "$2" > /dev/null' \
        sh "$R" "$ROOT/test/jit/many_units_2000.mlir"
    result perf-map-fsize "$([ "$(st perf-map-fsize)" = 0 ] \
        && [ "$(grep -c '^eco-run: warning: cannot write the perf map: File too large$' "$WORK/perf-map-fsize.err")" = 1 ] \
        && echo 1 || echo 0)" "status $(st perf-map-fsize), $(first_err perf-map-fsize)"
    rm -f "/tmp/perf-$pid.map"
else
    for c in perf-map perf-map-off perf-map-symlink perf-map-fsize; do skip $c "not Linux"; done
fi
if [ "$OS" = Linux ] && [ $LAZY = 1 ]; then
    run_pid perf-map-lazy $T0 env ECO_RUN_CRASH_REPORT=0 ECO_RUN_PERF_MAP=1 ECO_JIT_UNIT_MAX_OPS=$UMIN "$R" -O0 "$CN"
    PM="/tmp/perf-$pid.map"
    result perf-map-lazy "$(segv_ok "$(st perf-map-lazy)" && grep -qE ' __eco_body\.Crash_outer$' "$PM" \
        && grep -qE ' __eco_body\.Crash_null$' "$PM" && echo 1 || echo 0)" "status $(st perf-map-lazy)"
    rm -f "$PM"
else
    skip perf-map-lazy "not Linux or eager platform"
fi
if [ "$OS" = Linux ] && [ $JITLINK = 1 ]; then
    rm -rf "$WORK/jd"
    run_pid jitdump env ECO_RUN_JITDUMP=1 JITDUMPDIR="$WORK/jd" "$R" $LV "$M/exit_code.mlir"
    magic=$(od -A n -t x1 -N 4 "$WORK"/jd/.debug/jit/*/jit-$pid.dump 2>/dev/null | tr -s ' ' || true)
    # the dump holds code-load records, not only a header: main's body is named in one
    result jitdump "$([ "$(st jitdump)" = 37 ] && [ "$magic" = ' 44 54 69 4a' ] \
        && grep -aqF '__eco_body.eco_main' "$WORK"/jd/.debug/jit/*/jit-$pid.dump && echo 1 || echo 0)" \
        "status $(st jitdump), magic '$magic'"
    # Review round 2026-12-17, R7: under RLIMIT_FSIZE the jitdump file stops growing; SIGXFSZ does
    # not end the run, and the write error LLVM's writer reports at exit is a warning that keeps
    # the guest's status.
    rm -rf "$WORK/jdf"
    run_pid jitdump-fsize sh -c 'ulimit -f 8; exec env ECO_RUN_JITDUMP=1 JITDUMPDIR="$1" "$2" -O0 "$3" > /dev/null' \
        sh "$WORK/jdf" "$R" "$ROOT/test/jit/many_units_2000.mlir"
    result jitdump-fsize "$([ "$(st jitdump-fsize)" = 0 ] \
        && [ "$(grep -c '^eco-run: warning: ECO_RUN_JITDUMP: IO failure on output stream: File too large' "$WORK/jitdump-fsize.err")" = 1 ] \
        && ! grep -q 'LLVM error' "$WORK/jitdump-fsize.err" && echo 1 || echo 0)" \
        "status $(st jitdump-fsize), $(first_err jitdump-fsize)"
    # JITLink is the default here; RuntimeDyld is still selectable (11), so the warning is checked
    # with it.
    run jitdump-rtdyld-warns env ECO_JIT_LINKER=rtdyld ECO_RUN_JITDUMP=1 "$R" $LV "$M/exit_code.mlir"
elif [ "$OS" = Linux ]; then
    skip jitdump "RuntimeDyld"; skip jitdump-fsize "RuntimeDyld"
    run jitdump-rtdyld-warns env ECO_RUN_JITDUMP=1 "$R" $LV "$M/exit_code.mlir"
fi
if [ "$OS" = Linux ]; then
    result jitdump-rtdyld-warns "$([ "$(st jitdump-rtdyld-warns)" = 37 ] \
        && [ "$(grep -c 'needs the JITLink linker' "$WORK/jitdump-rtdyld-warns.err")" = 1 ] && echo 1 || echo 0)" \
        "status $(st jitdump-rtdyld-warns)"
else
    skip jitdump "not Linux"; skip jitdump-fsize "not Linux"; skip jitdump-rtdyld-warns "not Linux"
fi

if [ "$OS" = Linux ] || [ "$OS" = Darwin ]; then
    run crash-null t0 "$R" -O0 "$CN"
    ok=1; why=
    segv_ok "$(st crash-null)" || { ok=0; why="$why status $(st crash-null)"; }
    first_err crash-null | grep -q '^eco-run: crash_null: fatal signal' || { ok=0; why="$why first '$(first_err crash-null)'"; }
    grep -qE '#0 0x[0-9a-f]+ __eco_body\.Crash_null\+0x[0-9a-f]+ \[jit\]$' "$WORK/crash-null.err" || { ok=0; why="$why frame0"; }
    if [ "$STATS" = 1 ]; then grep -q '^=== GC Statistics ===$' "$WORK/crash-null.out" || { ok=0; why="$why stats"; }; fi
    result crash-null $ok "failed:$why"
    # all_fp <tag>: crash-null's checks, then the callers in order
    all_fp() {
        segv_ok "$(st $1)" && first_err $1 | grep -q '^eco-run: crash_null: fatal signal' \
            && in_order "$WORK/$1.err" '#0 0x[0-9a-f]+ __eco_body\.Crash_null\+0x[0-9a-f]+ \[jit\]$' \
                ' __eco_body\.Crash_outer\+0x[0-9a-f]+ \[jit\]$' ' __eco_body\.eco_main\+0x[0-9a-f]+ \[jit\]$'
    }
    run crash-null-all-fp t0 env ECO_FP_LEAF=0 "$R" -O0 "$CN"
    result crash-null-all-fp "$(all_fp crash-null-all-fp && echo 1 || echo 0)" "status $(st crash-null-all-fp), $(first_err crash-null-all-fp)"
    run crash-null-eager env ECO_FP_LEAF=0 "$R" --eager -O0 "$CN"
    result crash-null-eager "$(all_fp crash-null-eager && echo 1 || echo 0)" "status $(st crash-null-eager), $(first_err crash-null-eager)"
    if [ $LAZY = 1 ]; then
        run crash-null-stubs t0 env ECO_FP_LEAF=0 ECO_JIT_UNIT_MAX_OPS=$UMIN "$R" -O0 "$CN"
        result crash-null-stubs "$(all_fp crash-null-stubs && ! grep -q '\[jit stub\]' "$WORK/crash-null-stubs.err" && echo 1 || echo 0)" \
            "status $(st crash-null-stubs)"
    else
        skip crash-null-stubs "eager platform"
    fi
    "$BOOT" -O=0 "$CN" -o "$WORK/crash_null.exe" > "$WORK/crash_null.lower.log" 2>&1 || true
    if have "$WORK/crash_null.exe"; then
        run crash-native "$WORK/crash_null.exe"
        result crash-null-native-parity "$([ "$(st crash-native)" = "$(st crash-null)" ] && echo 1 || echo 0)" \
            "native $(st crash-native), eco-run $(st crash-null)"
    else
        result crash-null-native-parity 0 "crash_null.exe was not built"
    fi
    run crash-report-off env ECO_RUN_CRASH_REPORT=0 "$R" -O0 "$CN"
    result crash-report-off "$([ "$(st crash-report-off)" = "$(st crash-null)" ] && ! grep -q '^eco-run:' "$WORK/crash-report-off.err" && echo 1 || echo 0)" \
        "status $(st crash-report-off), $(first_err crash-report-off)"
    result crash-no-llvm-handler "$(! grep -qE 'PLEASE submit a bug report|Stack dump:' "$WORK/crash-null.err" && echo 1 || echo 0)" \
        "an LLVM stack dump in crash-null's stderr"
    if have "$SLEEP"; then
        F=$(ready crash-sent-signal)
        "$R" $LV --ready-file="$F" "$SLEEP" > "$WORK/crash-sent-signal.out" 2> "$WORK/crash-sent-signal.err" & pid=$!
        i=0; while ! is_ready "$F" && [ $i -lt 300 ]; do sleep 0.1; i=$((i + 1)); done
        kill -SEGV $pid 2>/dev/null || true
        rc=0; wait $pid || rc=$?; echo $rc > "$WORK/crash-sent-signal.rc"
        # The kernel gives a process-directed signal to the main thread when it does not block it
        # (eco-run's main thread waits for the program thread): the program's wording, sent (no
        # fault address), and a frame line; never an internal error of a compile thread.
        result crash-sent-signal "$(segv_ok "$(st crash-sent-signal)" \
            && [ "$(first_err crash-sent-signal)" = 'eco-run: SleepRun: fatal signal 11 (SIGSEGV)' ] \
            && grep -q '^eco-run:   #0 0x' "$WORK/crash-sent-signal.err" && echo 1 || echo 0)" \
            "status $(st crash-sent-signal), $(first_err crash-sent-signal)"
    else
        result crash-sent-signal 0 "SleepRun did not compile"
    fi
    if have "$DEEP" && [ -f "$WORK/over-native.rc" ] && [ -n "${D:-}" ]; then
        run crash-overflow "$R" $LV "$DEEP" -- $((2 * D))
        result crash-overflow "$([ "$(st crash-overflow)" = "$(st over-native)" ] && grep -q 'stack overflow' "$WORK/crash-overflow.err" \
            && grep -q ' \[jit\]$' "$WORK/crash-overflow.err" && echo 1 || echo 0)" \
            "status $(st crash-overflow) native $(st over-native), $(first_err crash-overflow)"
    else
        result crash-overflow 0 "DeepRecursionRun did not compile or lower"
    fi
    # Review round 2026-12-17, R1 and R2: a crash and a stack overflow in the global initialiser,
    # on the program thread before main, with eight compile threads whose stacks may lie next to
    # its own. The program thread is registered before the initialiser runs: whole backtrace, the
    # program's wording, a stack overflow named.
    run crash-null-init env ECO_FP_LEAF=0 "$R" -O0 --jit-threads=8 "$M/crash_null_init.mlir"
    ok=1; why=
    segv_ok "$(st crash-null-init)" || { ok=0; why="$why status $(st crash-null-init)"; }
    first_err crash-null-init | grep -q '^eco-run: crash_null_init: fatal signal 11 (SIGSEGV), fault address 0x0$' \
        || { ok=0; why="$why first '$(first_err crash-null-init)'"; }
    grep -q 'JIT compile thread' "$WORK/crash-null-init.err" && { ok=0; why="$why compile-thread"; }
    grep -q 'no further frames' "$WORK/crash-null-init.err" && { ok=0; why="$why no-further-frames"; }
    in_order "$WORK/crash-null-init.err" '#0 0x[0-9a-f]+ __eco_body\.Crash_null\+0x[0-9a-f]+ \[jit\]$' \
        '#1 0x[0-9a-f]+ __eco_body\.__eco_init_globals\+0x[0-9a-f]+ \[jit\]$' || { ok=0; why="$why frames"; }
    result crash-null-init $ok "failed:$why"
    run crash-overflow-init "$R" -O0 "$M/overflow_init.mlir"
    result crash-overflow-init "$(segv_ok "$(st crash-overflow-init)" \
        && first_err crash-overflow-init | grep -q '^eco-run: overflow_init: stack overflow (fatal signal 11 (SIGSEGV)); the program stack is 64 MiB$' \
        && grep -q ' __eco_body\.Overflow_down+0x[0-9a-f]* \[jit\]$' "$WORK/crash-overflow-init.err" && echo 1 || echo 0)" \
        "status $(st crash-overflow-init), '$(first_err crash-overflow-init)'"
    # R4: a 600-byte function name is cut, and every report line still ends with its newline: no
    # line holds two "eco-run:" (dash itself adds a "Segmentation fault" line to the file).
    LONG=Crash_$(awk 'BEGIN { while (n++ < 600) printf "x" }')
    sed "s/Crash_null/$LONG/g" "$CN" > "$WORK/crash_long.mlir"
    run crash-long-name t0 env ECO_FP_LEAF=0 "$R" -O0 "$WORK/crash_long.mlir"
    result crash-long-name "$(segv_ok "$(st crash-long-name)" \
        && filt_err "$WORK/crash-long-name.err" | awk '/eco-run:/ && (!/^eco-run:/ || gsub(/eco-run:/, "&") != 1) { bad = 1 } END { exit bad }' \
        && grep -q '^eco-run:   #0 0x[0-9a-f]* __eco_body\.Crash_xxx' "$WORK/crash-long-name.err" \
        && grep -q '^eco-run:   #1 0x[0-9a-f]* __eco_body\.Crash_outer+0x[0-9a-f]* \[jit\]$' "$WORK/crash-long-name.err" \
        && echo 1 || echo 0)" "status $(st crash-long-name), $(filt_err "$WORK/crash-long-name.err" | head -3 | cut -c1-60 | tr '\n' '|')"
    # Test gap 1: the report and the perf map name the same functions when every unit comes from
    # the object cache. Runs until a run links only hits (the first run's stores race its crash).
    if [ "$OS" = Linux ]; then
        rm -rf "$WORK/cc"
        names_of() { sed -n 's/^eco-run:   #[0-9]* 0x[0-9a-f]* \([^+]*\)+0x[0-9a-f]* \[jit\]$/\1/p' "$1"; }
        i=0; settled=0
        while [ $i -lt 5 ] && [ $settled = 0 ]; do
            i=$((i + 1)); rm -f "$WORK/cc.tsv"
            run_pid crash-null-cached $T0 env ECO_FP_LEAF=0 ECO_JIT_UNIT_MAX_OPS=$UMIN ECO_RUN_PERF_MAP=1 \
                ECO_RUN_CACHE_REPORT="$WORK/cc.tsv" "$R" -O0 --speculate=off --cache-dir="$WORK/cc" "$CN"
            awk '{ print $3 }' "/tmp/perf-$pid.map" 2>/dev/null | sort > "$WORK/cc-perf.$i" || true
            rm -f "/tmp/perf-$pid.map"
            names_of "$WORK/crash-null-cached.err" > "$WORK/cc-frames.$i"
            if [ $i = 1 ]; then
                cp "$WORK/cc-perf.1" "$WORK/cc-perf.fresh"; cp "$WORK/cc-frames.1" "$WORK/cc-frames.fresh"
            fi
            awk -F '\t' '$1 == "linked" { n++; if ($6 != "hit") miss++ } END { exit !(n > 0 && miss == 0) }' "$WORK/cc.tsv" \
                && settled=1
        done
        ok=1; why=
        [ $settled = 1 ] || { ok=0; why="$why not-settled"; }
        segv_ok "$(st crash-null-cached)" || { ok=0; why="$why status $(st crash-null-cached)"; }
        [ "$(awk -F '\t' '$1 == "linked"' "$WORK/cc.tsv" | wc -l)" -ge 4 ] || { ok=0; why="$why units"; }
        [ -s "$WORK/cc-frames.fresh" ] && cmp -s "$WORK/cc-frames.fresh" "$WORK/cc-frames.$i" || { ok=0; why="$why frames"; }
        [ -s "$WORK/cc-perf.fresh" ] && cmp -s "$WORK/cc-perf.fresh" "$WORK/cc-perf.$i" || { ok=0; why="$why perf-names"; }
        grep -qx '__eco_body.Crash_null' "$WORK/cc-perf.$i" || { ok=0; why="$why perf-null"; }
        result crash-null-cached $ok "failed:$why (runs $i)"
    else
        skip crash-null-cached "not Linux"
    fi
else
    for c in crash-null crash-null-all-fp crash-null-eager crash-null-stubs crash-null-native-parity \
             crash-report-off crash-no-llvm-handler crash-sent-signal crash-overflow crash-null-init \
             crash-overflow-init crash-long-name crash-null-cached; do skip $c "not Linux"; done
fi

if [ "$OS" = Linux ] && [ $LAZY = 1 ] && [ $GDB = 1 ]; then
    PASSSEGV='handle SIGSEGV nostop noprint pass'
    # gdb's own environment commands: under `env` gdb would not find eco-run's symbols
    NOSPEC='set environment ECO_RUN_SPECULATE=off'; UNITS="set environment ECO_JIT_UNIT_MAX_OPS=$UMIN"
    # The cases below that are about a first call, a speculative lowering or tier-0 names run with
    # tiering off: a run under gdb tiers (counting needs no signal), and in the forced sync leg a
    # unit is at tier 1 before its first call returns, so its frames are __eco_hot.<f> and the
    # next lowering may be a tier job's ($NOTIER). The -tier cases further down are the tiered ones.
    gdb_crash crash-in-resolver -ex "$NOSPEC" -ex "$UNITS" -ex "$NOTIER" -ex 'break *eco_jit_resolve' -ex run -ex delete \
        -ex "$PASSSEGV" -ex 'signal SIGSEGV' --args "$R" -O0 "$CN"
    ok=1; why=
    grep '^eco-run: ' "$WORK/crash-in-resolver.out" | head -1 | grep -q '^eco-run: crash_null: fatal signal 11 (SIGSEGV)' || { ok=0; why="$why first"; }
    in_order "$WORK/crash-in-resolver.out" '#0 0x[0-9a-f]+ eco_jit_resolve\+0x[0-9a-f]+ \[eco-run, nearest export\]$' \
        '#1 0x[0-9a-f]+ __eco_jit_resolver\+0x[0-9a-f]+ \[eco-run, nearest export\]$' \
        ' __eco_body\.eco_main\+0x[0-9a-f]+ \[jit\]$' || { ok=0; why="$why frames"; }
    gdb_terminated crash-in-resolver || { ok=0; why="$why not-terminated"; }
    result crash-in-resolver $ok "failed:$why"

    # Tiering off: the case is about a first call's lowering, and in a forced tiered leg the
    # next lowering after the first resolve may be a tier job's (before 2026-12-19 a run under
    # gdb never tiered; a counting run does).
    gdb_crash crash-compile-thread -ex "$NOSPEC" -ex "$UNITS" -ex 'set environment ECO_RUN_TIER=off' -ex 'break eco_jit_resolve' -ex run -ex delete \
        -ex "break $LOWER_FN" -ex continue -ex delete -ex "$PASSSEGV" -ex 'signal SIGSEGV' --args "$R" -O0 "$CN"
    l=$(grep '^eco-run: ' "$WORK/crash-compile-thread.out" | head -1)
    result crash-compile-thread "$(echo "$l" | grep -q '^eco-run: internal error: fatal signal 11 (SIGSEGV) on a JIT compile thread while lowering' \
        && echo "$l" | grep -q Crash_outer && ! echo "$l" | grep -q ' (speculative)' && gdb_terminated crash-compile-thread && echo 1 || echo 0)" "first '$l'"

    # Tiering 12, B4: a crash on the external-name check's own thread is reported with its stack,
    # as a compile thread's (SYS_011), and ends the run by the signal. Run on the test host
    # (ECO_RUN_TIERTEST, or the tier legs' own binary) with its hold (ECO_RUN_TIER_TEST_HOLD=
    # extern-check): the job walks only once every other start-up stage ended. Without it start-up
    # creates threads beside the crash, and gdb loses a process that dies by a signal while a
    # thread is being created ("wait returned unexpected status", "No unwaited-for children").
    gdb_crash crash-extern-check -ex "$NOTIER" -ex 'set environment ECO_RUN_TIER_TEST_HOLD=extern-check' \
        -ex 'break eco::externalDeclarationNames' -ex run -ex delete \
        -ex "$PASSSEGV" -ex 'signal SIGSEGV' --args "${TIERTEST:-$R}" $LV "$M/exit_code.mlir"
    l=$(grep '^eco-run: ' "$WORK/crash-extern-check.out" | head -1)
    result crash-extern-check "$([ "$l" = 'eco-run: internal error: fatal signal 11 (SIGSEGV) on a JIT compile thread' ] \
        && grep -q '^eco-run: backtrace' "$WORK/crash-extern-check.out" && gdb_terminated crash-extern-check && echo 1 || echo 0)" "first '$l'"

    if have "$SLEEP"; then
        gdb_crash crash-compile-thread-speculative -ex "$NOTIER" -ex "break $LOWER_FN if $SPEC_COND" -ex run -ex delete -ex "$PASSSEGV" \
            -ex 'signal SIGSEGV' --args "$R" $LV --speculate=plan --jit-threads=2 "$SLEEP"
        l=$(grep '^eco-run: ' "$WORK/crash-compile-thread-speculative.out" | head -1)
        result crash-compile-thread-speculative "$(echo "$l" | grep -q '^eco-run: internal error: fatal signal 11 (SIGSEGV) on a JIT compile thread while lowering .* (speculative)$' \
            && gdb_terminated crash-compile-thread-speculative && echo 1 || echo 0)" "first '$l'"
        # The call runs with the scheduler locked: otherwise the other compile thread runs during it and
        # can stop the process mid-call (the parked note is then never written).
        gdb_crash crash-parked-listed -ex "$NOTIER" -ex "break $LOWER_FN if $SPEC_COND" -ex run -ex delete \
            -ex 'set scheduler-locking on' -ex 'call (void)eco::run::noteCrashReporterParked("injected")' \
            -ex 'set scheduler-locking off' -ex "$PASSSEGV" -ex 'signal SIGSEGV' \
            --args "$R" $LV --speculate=plan --jit-threads=2 "$SLEEP"
        result crash-parked-listed "$(in_order "$WORK/crash-parked-listed.out" ' on a JIT compile thread while lowering .* \(speculative\)$' \
            '^eco-run: compile thread [0-9]+: parked after LLVM error: injected \(while lowering .*, speculative\)$' \
            && gdb_terminated crash-parked-listed && echo 1 || echo 0)" \
            "$(grep -E '^eco-run: |^(warning|Error|No symbol|Cannot|The program)' "$WORK/crash-parked-listed.out" | tr '\n' '|')"
    else
        result crash-compile-thread-speculative 0 "SleepRun did not compile"
        result crash-parked-listed 0 "SleepRun did not compile"
    fi
else
    for c in crash-in-resolver crash-compile-thread crash-extern-check crash-compile-thread-speculative crash-parked-listed; do
        skip $c "not Linux, eager platform or no gdb"
    done
fi

if [ "$OS" = Linux ] && [ $JITLINK = 1 ] && [ $GDB = 1 ]; then
    timeout 300 gdb -q -batch -ex "$GDB_SAMPLE" -ex "$NOTIER" -ex run -ex bt --args "$R" -O0 "$CN" > "$WORK/gdb-names.out" 2>&1 < /dev/null || true
    l=$(grep -m1 '^#0' "$WORK/gdb-names.out" || true)
    result gdb-names "$(echo "$l" | grep -q Crash_null && echo 1 || echo 0)" "'$l'"
    timeout 300 gdb -q -batch -ex "$GDB_SAMPLE" -ex 'set environment ECO_RUN_DEBUGGER=0' -ex run -ex bt --args "$R" -O0 "$CN" \
        > "$WORK/gdb-names-off.out" 2>&1 < /dev/null || true
    l=$(grep -m1 '^#0' "$WORK/gdb-names-off.out" || true)
    result gdb-names-off "$(echo "$l" | grep -qF '??' && ! echo "$l" | grep -q Crash_null && echo 1 || echo 0)" "'$l'"
else
    skip gdb-names "not Linux, RuntimeDyld or no gdb"; skip gdb-names-off "not Linux, RuntimeDyld or no gdb"
fi

# ========== Tooling sees tier-1 code (plans/eco-run-tiering-08-tooling.md) ==========
#
# A unit that tiering lowered again has two bodies: __eco_body.<f> (tier 0) and __eco_hot.<f>
# (tier 1). Every tool names both, raw. The cases that need a function to be at tier 1 at a known
# point run on the test host (eco-run-tiertest) in sync mode with Crash_probe as the one selected
# unit (ECO_RUN_TIER_TEST_SELECT=list:): its unit is lowered again and published inside the pause
# of its first call, so its second call, which crashes, is in tier-1 code in every run, and its
# caller eco_main stays at tier 0. No run is repeated and nothing depends on how long the program
# or a tier-up takes. (Until tiering step 10 these cases ran the stock eco-run with forced tiering
# and repeated a run in which the tier-up came too late.) crash-in-cold-after-redirect, the frame
# that is still in tier-0 code after its unit's slot was redirected, has no forced form: it runs
# only with ECO_RUN_TESTS_DEV_TIMING=1 (a development check, not a gate), and the engine case
# JitTooling/tierCrashInColdAfterRedirect is its deterministic proof. The cases assert what they
# expect of the two names and nothing about other names.
CT="$M/crash_tier.mlir"
TIER_COND="(int)'eco::jit::(anonymous namespace)::tlLoweringReason' == 4"   # LowerReason::TierUp
if [ "$TIERMODE" = tier ]; then
    skip tier-tooling-cases "a forced tiering leg: the cases set their own variables and run in the default leg"
elif [ "$OS" = Linux ] && [ "$(uname -m)" = x86_64 ] && [ $LAZY = 1 ]; then
    # (env, not the notier function: run_pid needs the pid of eco-run itself, which env execs)
    tier_run() { tag=$1; shift; run_pid "$tag" env -u ECO_RUN_TIER_TEST_SYNC -u ECO_RUN_TIER_TEST_DRAIN \
        -u ECO_RUN_TIER_TEST_DETECT -u ECO_RUN_TIER_TEST_HOT_CALLS ECO_FP_LEAF=0 ECO_JIT_UNIT_MAX_OPS=$UMIN \
        ECO_RUN_TIER=on ECO_RUN_TIER_HOT_MS=0 ECO_RUN_PERF_MAP=1 "$@"; cp "/tmp/perf-$pid.map" "$WORK/$tag.map" 2>/dev/null || : > "$WORK/$tag.map"
        rm -f "/tmp/perf-$pid.map"; }
    # The test host's sync mode with Crash_probe's unit as the one tiered (one function per unit).
    echo Crash_probe > "$WORK/tier-probe.list"
    sync_probe() { tag=$1; shift; tier_run "$tag" env ECO_RUN_TIER_TEST_SYNC=1 \
        ECO_RUN_TIER_TEST_SELECT="list:$WORK/tier-probe.list" "$@"; }
    # frame_in <tag> <n> <symbol>: frame #n of the report is `<symbol>+0x.. [jit]` and its address
    # lies in the perf map's range of that symbol
    frame_in() { a=$(sed -n "s/^eco-run:   #$2 0x\([0-9a-f]*\) $3+0x[0-9a-f]* \[jit\]\$/\1/p" "$WORK/$1.err" | head -1)
        [ -n "$a" ] && awk -v a="$a" -v n="$3" '$3 == n { print a, $1, $2 }' "$WORK/$1.map" \
            | python3 -I -c 'import sys
rows = [[int(x, 16) for x in l.split()] for l in sys.stdin]
sys.exit(0 if len(rows) == 1 and rows[0][1] <= rows[0][0] < rows[0][1] + rows[0][2] else 1)'; }

    if [ -n "$TIERTEST" ]; then
    sync_probe crash-in-hot "$TIERTEST" -O0 --speculate=off "$CT"
    ok=1; why=
    grep -q ' __eco_hot\.Crash_probe$' "$WORK/crash-in-hot.map" || { ok=0; why="$why no-tier-1-line"; }
    segv_ok "$(st crash-in-hot)" || { ok=0; why="$why status $(st crash-in-hot)"; }
    [ "$(first_err crash-in-hot)" = 'eco-run: crash_tier: fatal signal 11 (SIGSEGV), fault address 0x0' ] \
        || { ok=0; why="$why first '$(first_err crash-in-hot)'"; }
    frame_in crash-in-hot 0 __eco_hot.Crash_probe || { ok=0; why="$why frame0"; }
    frame_in crash-in-hot 1 __eco_body.eco_main || { ok=0; why="$why frame1"; }
    result crash-in-hot $ok "failed:$why"

    # The perf map of that run: well-formed lines, a tier-0 line for every tier-1 line, and no
    # two ranges overlapping.
    result perf-map-tier "$(python3 -I -c 'import re, sys
rows, names = [], set()
for line in open(sys.argv[1]):
    m = re.fullmatch(r"([0-9a-f]+) ([0-9a-f]+) (.+)\n", line)
    if not m:
        sys.exit("bad line: " + line)
    rows.append((int(m[1], 16), int(m[2], 16), m[3]))
    names.add(m[3])
hot = [n for n in names if n.startswith("__eco_hot.")]
if not hot:
    sys.exit("no tier-1 line")
for n in hot:
    if "__eco_body." + n[len("__eco_hot."):] not in names:
        sys.exit("no tier-0 line for " + n)
rows.sort()
for a, b in zip(rows, rows[1:]):
    if a[0] + a[1] > b[0]:
        sys.exit("overlap: %s and %s" % (a[2], b[2]))' "$WORK/crash-in-hot.map" 2> "$WORK/perf-map-tier.err" && echo 1 || echo 0)" \
        "$(cat "$WORK/perf-map-tier.err"), $(wc -l < "$WORK/crash-in-hot.map") lines"

    else
        skip crash-in-hot "no eco-run-tiertest (ECO_RUN_TIERTEST)"; skip perf-map-tier "no eco-run-tiertest (ECO_RUN_TIERTEST)"
    fi

    if [ "${ECO_RUN_TESTS_DEV_TIMING:-}" = 1 ]; then
    # Mode 1: the spinning frame stays in tier-0 code after its unit's slot was redirected. The
    # unit log's `tier` row with outcome `hot` is written after the slot stores, so a row earlier
    # than the crash proves the redirect came first; a run without it is repeated.
    sed 's/%mode = llvm.mlir.constant(0 : i64)/%mode = llvm.mlir.constant(1 : i64)/' "$CT" > "$WORK/crash_tier_cold.mlir"
    i=0; intime=0
    while [ $i -lt 3 ] && [ $intime = 0 ]; do
        i=$((i + 1)); rm -f "$WORK"/cold.*.csv
        tier_run crash-in-cold env ECO_RUN_UNIT_LOG="$WORK/cold" "$R" -O0 --speculate=off "$WORK/crash_tier_cold.mlir"
        u=$(awk -F, '$2 == "Crash_spin" { print $3 }' "$WORK/cold.functions.csv" 2>/dev/null || true)
        if [ -n "$u" ] && awk -F, -v u="$u" '$1 == u && $2 == "tier" && $NF == "hot" { f = 1 } END { exit !f }' \
            "$WORK/cold.events.csv" 2>/dev/null; then intime=1; fi
    done
    ok=1; why=
    [ $intime = 1 ] || { ok=0; why="$why tier-up-never-in-time"; }
    segv_ok "$(st crash-in-cold)" || { ok=0; why="$why status $(st crash-in-cold)"; }
    frame_in crash-in-cold 0 __eco_body.Crash_spin || { ok=0; why="$why frame0"; }
    frame_in crash-in-cold 1 __eco_body.eco_main || { ok=0; why="$why frame1"; }
    grep -q ' __eco_hot\.Crash_spin$' "$WORK/crash-in-cold.map" || { ok=0; why="$why no-hot-line"; }
    result crash-in-cold-after-redirect $ok "failed:$why (runs $i)"
    else
        skip crash-in-cold-after-redirect "timing-dependent: a development check (ECO_RUN_TESTS_DEV_TIMING=1); JitTooling/tierCrashInColdAfterRedirect is the gate's proof"
    fi

    if [ $JITLINK = 1 ] && [ -n "$TIERTEST" ]; then
        rm -rf "$WORK/jdt"; mkdir -p "$WORK/jdt"
        sync_probe jitdump-tier env ECO_RUN_JITDUMP=1 JITDUMPDIR="$WORK/jdt" "$TIERTEST" -O0 --speculate=off "$CT"
        JD=$(find "$WORK/jdt" -name "jit-$pid.dump" | head -1)
        result jitdump-tier "$(grep -q ' __eco_hot\.Crash_probe$' "$WORK/jitdump-tier.map" && [ -n "$JD" ] \
            && grep -aq '__eco_hot\.Crash_probe' "$JD" && grep -aq '__eco_body\.Crash_probe' "$JD" && echo 1 || echo 0)" \
            "dump '${JD:-missing}'"
    else
        skip jitdump-tier "RuntimeDyld or no eco-run-tiertest (ECO_RUN_TIERTEST)"
    fi

    if [ $GDB = 1 ]; then
        # gdb's own environment commands, as above.
        gdb_crash_tier() { tag=$1; shift; gdb_crash "$tag" -ex 'set environment ECO_RUN_TIER=on' \
            -ex 'set environment ECO_RUN_TIER_HOT_MS=0' -ex "set environment ECO_JIT_UNIT_MAX_OPS=$UMIN" \
            -ex 'set environment ECO_RUN_SPECULATE=off' -ex 'set environment ECO_FP_LEAF=0' "$@"; }
        # A run started under a debugger tiers under the default detector (it uses no signal), and
        # gdb names the tier-1 body the program stops in.
        if [ $JITLINK = 1 ] && [ -n "$TIERTEST" ]; then
            gdb_crash_tier gdb-names-tier -ex 'set environment ECO_RUN_TIER_TEST_SYNC=1' \
                -ex "set environment ECO_RUN_TIER_TEST_SELECT=list:$WORK/tier-probe.list" \
                -ex run -ex bt --args "$TIERTEST" -O0 --verbose "$CT"
            l=$(grep -m1 '^#0' "$WORK/gdb-names-tier.out" || true)
            result gdb-names-tier "$(echo "$l" | grep -q '__eco_hot\.Crash_probe' \
                && grep -q '^eco-run: tier: on ' "$WORK/gdb-names-tier.out" \
                && grep -q ' in __eco_body\.eco_main ' "$WORK/gdb-names-tier.out" && echo 1 || echo 0)" "'$l'"
        else
            skip gdb-names-tier "RuntimeDyld or no eco-run-tiertest (ECO_RUN_TIERTEST)"
        fi
        # Only a detector that samples (a test-host choice) keeps a traced run untiered: gdb would
        # stop at every sample.
        if [ -n "$TIERTEST" ]; then
            timeout 300 gdb -q -batch -ex "$GDB_SAMPLE" -ex 'set environment ECO_RUN_TIER=on' \
                -ex 'set environment ECO_RUN_TIER_TEST_DETECT=sample' -ex 'unset environment ECO_RUN_TIER_HOT_MS' -ex run \
                --args "$TIERTEST" -O0 --verbose "$M/exit_code.mlir" > "$WORK/gdb-tier-off.out" 2>&1 < /dev/null || true
            result gdb-tier-off-debugger "$(grep -qx 'eco-run: tier: off (debugger)' "$WORK/gdb-tier-off.out" \
                && grep -q 'exited with code 045' "$WORK/gdb-tier-off.out" && echo 1 || echo 0)" \
                "$(grep -E '^eco-run: tier|exited with' "$WORK/gdb-tier-off.out" | tr '\n' '|')"
        else
            skip gdb-tier-off-debugger "no eco-run-tiertest (ECO_RUN_TIERTEST)"
        fi
        PASSSEGV='handle SIGSEGV nostop noprint pass'
        # A crash on a compile thread in a tier job, and in the build of the tier-up level's split
        # facts, which is no unit's work.
        gdb_crash_tier crash-compile-thread-tier -ex "break $LOWER_FN if $TIER_COND" -ex run -ex delete \
            -ex "$PASSSEGV" -ex 'signal SIGSEGV' --args "$R" -O0 "$CT"
        l=$(grep '^eco-run: ' "$WORK/crash-compile-thread-tier.out" | head -1)
        result crash-compile-thread-tier "$(echo "$l" | grep -Eq '^eco-run: internal error: fatal signal 11 \(SIGSEGV\) on a JIT compile thread while lowering .* \(tier-up\)$' \
            && gdb_terminated crash-compile-thread-tier && echo 1 || echo 0)" "first '$l'"
        gdb_crash_tier crash-parked-listed-tier -ex "break $LOWER_FN if $TIER_COND" -ex run -ex delete \
            -ex 'set scheduler-locking on' -ex 'call (void)eco::run::noteCrashReporterParked("injected")' \
            -ex 'set scheduler-locking off' -ex "$PASSSEGV" -ex 'signal SIGSEGV' --args "$R" -O0 "$CT"
        result crash-parked-listed-tier "$(in_order "$WORK/crash-parked-listed-tier.out" ' on a JIT compile thread while lowering .* \(tier-up\)$' \
            '^eco-run: compile thread [0-9]+: parked after LLVM error: injected \(while lowering .*, tier-up\)$' \
            && gdb_terminated crash-parked-listed-tier && echo 1 || echo 0)" \
            "$(grep -E '^eco-run: |^(warning|Error|No symbol|Cannot|The program)' "$WORK/crash-parked-listed-tier.out" | tr '\n' '|')"
        gdb_crash_tier crash-tier-facts -ex "break eco::buildSplitFacts if $TIER_COND" -ex run -ex delete \
            -ex "$PASSSEGV" -ex 'signal SIGSEGV' --args "$R" -O0 "$CT"
        l=$(grep '^eco-run: ' "$WORK/crash-tier-facts.out" | head -1)
        result crash-tier-facts "$([ "$l" = 'eco-run: internal error: fatal signal 11 (SIGSEGV) on a JIT compile thread while lowering <tier split facts> (tier-up)' ] \
            && gdb_terminated crash-tier-facts && echo 1 || echo 0)" "first '$l'"
    else
        for c in gdb-names-tier gdb-tier-off-debugger crash-compile-thread-tier crash-parked-listed-tier crash-tier-facts; do
            skip $c "no gdb"
        done
    fi
else
    for c in crash-in-hot perf-map-tier crash-in-cold-after-redirect jitdump-tier gdb-names-tier gdb-tier-off-debugger \
             crash-compile-thread-tier crash-parked-listed-tier crash-tier-facts; do
        skip $c "not Linux x86-64 or eager platform (no tiering)"
    done
fi

VB="$BUILD/compiler/version/Compiler/Elm/Version_Build.elm"
want=$(awk '/^userFacing =/ { getline; gsub(/[ "]/, ""); print }' "$VB" 2>/dev/null || true)
result version-matches-eco "$([ -n "$want" ] && [ "$(head -1 "$WORK/version.out")" = "eco-run $want" ] && echo 1 || echo 0)" \
    "'$(head -1 "$WORK/version.out")' against '$want'"

ok=1; why=
for w in ECO_RUN_PERF_MAP ECO_RUN_JITDUMP ECO_RUN_DEBUGGER ECO_RUN_CRASH_REPORT ECO_RUN_CODE_SLAB_MB \
         ECO_RUN_UNIT_LOG ECO_RUN_SPECULATE ECO_JIT_UNIT_MAX_OPS ECO_JIT_EAGER --eager --jit-threads \
         --speculate ECO_JIT_LINKER --tier=off\|on ECO_RUN_TIER= ECO_RUN_TIER_HOT_MS docs/eco-run.md; do
    grep -qF -- "$w" "$WORK/help.out" || { ok=0; why="$why $w"; }
done
result help-env $ok "missing:$why"

if [ "$OS" = Linux ] || [ "$OS" = Darwin ]; then
    ok=0
    if [ "$(st linker-probe)" = 37 ]; then
        if [ "$OS" = Linux ] && [ "$(uname -m)" = x86_64 ]; then
            ! grep -q '^eco-run: lazy: off' "$WORK/linker-probe.err" && ok=1
        else
            has_line linker-probe 'eco-run: lazy: off (platform)' && ok=1
        fi
    fi
    result lazy-platform-line $ok "status $(st linker-probe)"
else
    skip lazy-platform-line "not Linux"
fi

# ========== The object cache, end to end (sub-plan 13, run_cache_test.py) ==========

cache_rc=0
python3 -I "$ROOT/test/eco-run/run_cache_test.py" --eco-run "$R" --work "$WORK" \
    --mlir "$M" --tool "$CACHE_TOOL" ${TIERTEST:+--tier-eco-run "$TIERTEST"} > "$WORK/cache-tests.log" 2>&1 || cache_rc=$?
cat "$WORK/cache-tests.log"
cache_cases=$(grep -cE '^(PASS|FAIL) eco-run/cache-' "$WORK/cache-tests.log" || true)
cases=$((cases + cache_cases))
failed=$((failed + cache_rc))

if [ "$TIERMODE" = tier ]; then
    # Programs with no eligible unit are exempt from the forced leg's check; say which runs.
    exempt=$(grep -l 'tier test: no eligible unit' "$WORK"/*.err 2>/dev/null | sed 's|.*/||; s|\.err$||' | tr '\n' ' ' || true)
    echo "eco-run: runs exempt from the tier check (no eligible unit): ${exempt:-none}"
fi
echo "eco-run: $cases cases, $failed failed"
[ $failed = 0 ]
