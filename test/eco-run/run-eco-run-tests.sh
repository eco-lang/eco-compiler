#!/bin/sh
# The eco-run host's own checks (plans/eco-run-jit-07-host-binary.md, "Tests"): the command line,
# the exit statuses and the ready file (SYS_009 EcoRunHostContract), lazy and eager modes,
# speculation, the lowering report at exit, guest argv, exit paths, deep recursion, a small
# nursery, a closed pipe, parity of a handful of programs with their native executables, and the
# tooling of plans/eco-run-jit-15-tooling-and-release.md (perf map, jitdump, debugger names, the
# crash report).
#
#   usage: run-eco-run-tests.sh <repo-root> <build-dir> <eco-run> <eco-boot-native> <node> <stats>
#                               <cache-tool>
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
# eco-run's default level is -O0 (2026-12-18); the cases were written against -O2, the old
# default, so every run of a program names its level ("$R" -O2 unless the case is about another).
BOOT=${4:?$USAGE}
NODE=${5:?$USAGE}
STATS=${6:?$USAGE}
CACHE_TOOL=${7:?$USAGE}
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

# stdout without the GC statistics block and the blank lines before it
filt_out() { awk '/^=== GC Statistics ===$/ { exit } { buf[n++] = $0 }
  END { while (n > 0 && buf[n-1] == "") n--; for (i = 0; i < n; i++) print buf[i] }' "$1"; }
# stderr without the [gc-stats] lines and blank lines
filt_err() { grep -v '^\[gc-stats\]' "$1" | grep -v '^$' || true; }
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
for P in HelloRun ArgsRun ExitRun DeepRecursionRun GcChurnRun PipeRun ArgsTest HttpServerMethodsTest CacheEdit SleepRun; do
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
    run jit-threads-bounds "$R" -O2 --jit-threads=$v "$M/exit_code.mlir"
    seen="$seen $(st jit-threads-bounds)"
    [ "$(st jit-threads-bounds)" = 37 ] || ok=0
done
result jit-threads-bounds $ok "statuses$seen"

run value-needs-equals "$R" --ready-file x.mlir
result value-needs-equals "$([ "$(st value-needs-equals)" = 125 ] && grep -q 'needs a value' "$WORK/value-needs-equals.err" && echo 1 || echo 0)" \
    "status $(st value-needs-equals)"

# cache-switches: --cache-dir and --no-cache, the later wins (sub-plan 13, Design 6)
run cs1 "$R" -O2 --cache-dir="$WORK/c1" "$M/exit_code.mlir"
run cs2 "$R" -O2 --no-cache "$M/exit_code.mlir"
run cs3 "$R" -O2 --verbose --no-cache --cache-dir="$WORK/c2" "$M/exit_code.mlir"
run cs4 "$R" -O2 --verbose --cache-dir="$WORK/c3" --no-cache "$M/exit_code.mlir"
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

# opt-level: -O0 without a level (eco's dev mode), --optimize is -O2, and the later of --optimize
# and -O<n> wins (plans/eco-run-jit-09-cli.md, 2026-12-18)
run lv-default "$R" --verbose "$M/exit_code.mlir"
run lv-optimize "$R" --verbose --optimize "$M/exit_code.mlir"
run lv-optimize-O1 "$R" --verbose --optimize -O1 "$M/exit_code.mlir"
run lv-O1-optimize "$R" --verbose -O1 --optimize "$M/exit_code.mlir"
ok=1; seen=""
for tw in lv-default:0 lv-optimize:2 lv-optimize-O1:1 lv-O1-optimize:2; do
    t=${tw%:*}; w=${tw#*:}
    { [ "$(st $t)" = 37 ] && grep -qx "eco-run: preparing $M/exit_code.mlir at -O$w" "$WORK/$t.err"; } \
        || { ok=0; seen="$seen $t:rc=$(st $t),$(grep '^eco-run: preparing' "$WORK/$t.err" | sed 's/.* at //')"; }
done
grep -qF -- '--optimize' "$WORK/help.out" || { ok=0; seen="$seen help has no --optimize"; }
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
run missing-file "$R" -O2 --ready-file="$F" "$WORK/none.mlir"
result missing-file "$([ "$(st missing-file)" = 125 ] && grep -q '^eco-run: cannot read' "$WORK/missing-file.err" && ! is_ready "$F" && echo 1 || echo 0)" \
    "status $(st missing-file)"

F=$(ready invalid-mlir)
run invalid-mlir "$R" -O2 --ready-file="$F" "$M/invalid_syntax.mlir"
result invalid-mlir "$([ "$(st invalid-mlir)" = 125 ] && grep -q '^eco-run: cannot load' "$WORK/invalid-mlir.err" && ! is_ready "$F" && echo 1 || echo 0)" \
    "status $(st invalid-mlir)"

F=$(ready lowering-failure)
run lowering-failure "$R" -O2 --ready-file="$F" "$M/unlowerable_op.mlir"
result lowering-failure "$([ "$(st lowering-failure)" = 125 ] && grep -q 'failed to legalize' "$WORK/lowering-failure.err" \
    && grep -q '^eco-run: lowering failed' "$WORK/lowering-failure.err" && ! is_ready "$F" && echo 1 || echo 0)" \
    "status $(st lowering-failure)"

F=$(ready link-failure)
run link-failure "$R" -O2 --ready-file="$F" "$M/undefined_symbol.mlir"
result link-failure "$([ "$(st link-failure)" = 125 ] && grep '^eco-run: ' "$WORK/link-failure.err" | grep -q eco_run_test_no_such_function \
    && ! is_ready "$F" && echo 1 || echo 0)" "status $(st link-failure)"

# ========== Modes ==========

run mode-lazy "$R" -O2 --verbose "$M/exit_code.mlir"
result mode-lazy "$([ "$(st mode-lazy)" = 37 ] && has_line mode-lazy "$(mode_line on)" && echo 1 || echo 0)" "status $(st mode-lazy)"

run mode-eager-flag "$R" -O2 --verbose --eager "$M/exit_code.mlir"
result mode-eager-flag "$([ "$(st mode-eager-flag)" = 37 ] && has_line mode-eager-flag "$(mode_line 'off (--eager)')" && echo 1 || echo 0)" \
    "status $(st mode-eager-flag)"

run mode-eager-env1 env ECO_JIT_EAGER=1 "$R" -O2 --verbose "$M/exit_code.mlir"
run mode-eager-env0 env ECO_JIT_EAGER=0 "$R" -O2 --verbose "$M/exit_code.mlir"
result mode-eager-env "$([ "$(st mode-eager-env1)" = 37 ] && [ "$(st mode-eager-env0)" = 37 ] \
    && has_line mode-eager-env1 "$(mode_line 'off (ECO_JIT_EAGER=1)')" && has_line mode-eager-env0 "$(mode_line on)" && echo 1 || echo 0)" \
    "statuses $(st mode-eager-env1) $(st mode-eager-env0)"

# ========== Exit statuses and the ready file ==========

F=$(ready exit-code)
run exit-code "$R" -O2 --ready-file="$F" "$M/exit_code.mlir"
result exit-code "$([ "$(st exit-code)" = 37 ] && is_ready "$F" && echo 1 || echo 0)" "status $(st exit-code)"

F=$(ready exit-code-eager)
run exit-code-eager "$R" -O2 --ready-file="$F" --eager "$M/exit_code.mlir"
result exit-code-eager "$([ "$(st exit-code-eager)" = 37 ] && is_ready "$F" && echo 1 || echo 0)" "status $(st exit-code-eager)"

F=$(ready exit-125-is-guest)
run exit-125-is-guest "$R" -O2 --ready-file="$F" "$WORK/exit_125.mlir"
result exit-125-is-guest "$([ "$(st exit-125-is-guest)" = 125 ] && is_ready "$F" && echo 1 || echo 0)" "status $(st exit-125-is-guest)"

F=$(ready exit-255)
run exit-255 "$R" -O2 --ready-file="$F" "$WORK/exit_255.mlir"
result exit-255 "$([ "$(st exit-255)" = 255 ] && is_ready "$F" && echo 1 || echo 0)" "status $(st exit-255)"

run ready-file-unwritable "$R" -O2 --ready-file="$WORK/no/such/dir/r" "$M/exit_code.mlir"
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
run late-lowering-failure "$R" -O2 --ready-file="$F" --verbose "$L"
if [ $LAZY = 1 ]; then
    order=$(awk '/^eco-run: guest main after/ { m = NR } /^eco-run: cannot lower or link / { f = NR }
                 END { print (m > 0 && f > m) ? 1 : 0 }' "$WORK/late-lowering-failure.err")
    result late-lowering-failure "$(late_lazy late-lowering-failure "$F" && [ "$order" = 1 ] && echo 1 || echo 0)" \
        "status $(st late-lowering-failure), order $order, $(filt_err "$WORK/late-lowering-failure.err" | tail -1)"
else
    result late-lowering-failure "$(late_eager late-lowering-failure "$F" && echo 1 || echo 0)" "status $(st late-lowering-failure)"
fi

F=$(ready late-lowering-failure-eager)
run late-lowering-failure-eager "$R" -O2 --ready-file="$F" --verbose --eager "$L"
result late-lowering-failure-eager "$(late_eager late-lowering-failure-eager "$F" && echo 1 || echo 0)" \
    "status $(st late-lowering-failure-eager), $(filt_err "$WORK/late-lowering-failure-eager.err" | tail -1)"

F=$(ready late-lowering-failure-speculate)
run late-lowering-failure-speculate "$R" -O2 --ready-file="$F" --speculate=plan --jit-threads=4 "$L"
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
    run spec-failure-uncalled "$R" -O2 --ready-file="$F" --verbose --speculate=plan --jit-threads=4 \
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
    run speculate-option "$R" -O2 "$v" "$M/exit_code.mlir"
    seen="$seen $(st speculate-option)"; [ "$(st speculate-option)" = 37 ] || ok=0
done
run speculate-option "$R" -O2 --speculate=off --speculate=plan "$M/exit_code.mlir"
seen="$seen $(st speculate-option)"; [ "$(st speculate-option)" = 37 ] || ok=0
result speculate-option $ok "statuses$seen"

run bad-spec1 "$R" -O2 --speculate=fast "$M/exit_code.mlir"
run bad-spec2 "$R" -O2 --speculate "$M/exit_code.mlir"
run bad-spec3 env ECO_RUN_SPECULATE=fast "$R" -O2 "$M/exit_code.mlir"
run bad-spec4 env ECO_RUN_SPECULATE= "$R" -O2 "$M/exit_code.mlir"
ok=1
for t in bad-spec1 bad-spec2 bad-spec3 bad-spec4; do [ "$(st $t)" = 125 ] || ok=0; done
grep -qF "eco-run: ECO_RUN_SPECULATE: expected off, plan or refs, got 'fast'" "$WORK/bad-spec3.err" || ok=0
result bad-speculate $ok "statuses $(st bad-spec1) $(st bad-spec2) $(st bad-spec3) $(st bad-spec4)"

if [ $LAZY = 1 ]; then
    run sv1 "$R" -O2 --verbose --speculate=plan --jit-threads=2 "$M/exit_code.mlir"
    run sv2 "$R" -O2 --verbose --eager --speculate=plan "$M/exit_code.mlir"
    run sv3 "$R" -O2 --verbose --speculate=plan --jit-threads=1 "$M/exit_code.mlir"
    run sv4 env ECO_RUN_SPECULATE=off "$R" -O2 --verbose --jit-threads=2 "$M/exit_code.mlir"
    ok=1
    for t in sv1 sv2 sv3 sv4; do [ "$(st $t)" = 37 ] || ok=0; done
    has_line sv1 'eco-run: speculate: plan' || ok=0
    has_line sv2 'eco-run: speculate: off (eager)' || ok=0
    has_line sv3 'eco-run: speculate: off (one compile thread)' || ok=0
    has_line sv4 'eco-run: speculate: off' || ok=0
    result speculate-verbose $ok "statuses $(st sv1) $(st sv2) $(st sv3) $(st sv4)"
else
    run sv1 "$R" -O2 --verbose "$M/exit_code.mlir"
    result speculate-verbose "$([ "$(st sv1)" = 37 ] && has_line sv1 'eco-run: speculate: off (platform)' && echo 1 || echo 0)" "status $(st sv1)"
fi

# ========== Elm programs ==========

# hello_ok <tag>: status 0, stdout the hello line, nothing of eco-run's own on stderr
hello_ok() {
    [ "$(st $1)" = 0 ] && [ "$(filt_out "$WORK/$1.out")" = 'Hello from eco-run' ] && [ -z "$(filt_err "$WORK/$1.err")" ]
}
if have "$HELLO"; then
    run hello-O0 "$R" -O0 "$HELLO"
    result hello-O0 "$(hello_ok hello-O0 && echo 1 || echo 0)" "status $(st hello-O0), $(filt_err "$WORK/hello-O0.err" | head -1)"
    run hello-O2 "$R" -O2 "$HELLO"
    result hello-O2 "$(hello_ok hello-O2 && echo 1 || echo 0)" "status $(st hello-O2), $(filt_err "$WORK/hello-O2.err" | head -1)"
    run hello-eager "$R" -O2 --eager "$HELLO"
    result hello-eager "$(hello_ok hello-eager && echo 1 || echo 0)" "status $(st hello-eager)"
    run hello-one-thread "$R" -O2 --jit-threads=1 "$HELLO"
    result hello-one-thread "$(hello_ok hello-one-thread && echo 1 || echo 0)" "status $(st hello-one-thread)"
    run hs1 "$R" -O2 --speculate=plan --jit-threads=4 "$HELLO"
    run hs2 "$R" -O2 --speculate=off --jit-threads=4 "$HELLO"
    run hs3 env ECO_JIT_UNIT_MAX_OPS=0 "$R" -O2 --speculate=plan --jit-threads=4 "$HELLO"
    result hello-speculate "$(hello_ok hs1 && hello_ok hs2 && hello_ok hs3 && echo 1 || echo 0)" \
        "statuses $(st hs1) $(st hs2) $(st hs3)"
    if have "$WORK/HelloRun.exe"; then
        run hello-native "$WORK/HelloRun.exe"
        run hello-jit "$R" -O2 "$HELLO"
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
    run args-default-name "$R" -O2 "$ARGS" -- x
    result args-default-name "$([ "$(filt_out "$WORK/args-default-name.out" | head -1)" = '[ArgsRun]' ] && echo 1 || echo 0)" \
        "first line '$(filt_out "$WORK/args-default-name.out" | head -1)'"
    if have "$WORK/ArgsRun.exe"; then
        run args-jit "$R" -O2 --program-name="$WORK/ArgsRun.exe" "$ARGS" -- a b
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
    run args-test "$R" -O2 "$WORK/ArgsTest.mlir" -- a b
    cat "$WORK/args-test.out" "$WORK/args-test.err" > "$WORK/args-test.all"
    result args-test "$([ "$(st args-test)" = 0 ] && check_lines "$WORK/proj/src/ArgsTest.elm" "$WORK/args-test.all" && echo 1 || echo 0)" \
        "status $(st args-test)"
else
    result args-test 0 "ArgsTest did not compile"
fi

if have "$EXITP"; then
    run exit-set "$R" -O2 "$EXITP" -- set 3
    result exit-set "$([ "$(st exit-set)" = 3 ] && [ "$(filt_out "$WORK/exit-set.out")" = exiting ] && echo 1 || echo 0)" "status $(st exit-set)"
    run exit-now "$R" -O2 "$EXITP" -- now 4
    result exit-now "$([ "$(st exit-now)" = 4 ] && [ "$(filt_out "$WORK/exit-now.out")" = exiting ] && echo 1 || echo 0)" "status $(st exit-now)"
    F=$(ready exit-now-125)
    run exit-now-125 "$R" -O2 --ready-file="$F" "$EXITP" -- now 125
    result exit-now-125 "$([ "$(st exit-now-125)" = 125 ] && is_ready "$F" && echo 1 || echo 0)" "status $(st exit-now-125)"
    run exit-now-speculate env ECO_LOWERING_STATS_CSV="$WORK/x.csv" "$R" -O2 --report-lowering --speculate=plan --jit-threads=4 "$EXITP" -- now 4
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
    run deep-lazy "$R" -O2 "$DEEP" -- $half
    run deep-eager "$R" -O2 --eager "$DEEP" -- $half
    if [ $ok = 1 ] && [ "$(st deep-lazy)" = 0 ] && [ "$(st deep-eager)" = 0 ] \
        && [ "$(filt_out "$WORK/deep-lazy.out")" = "$(filt_out "$WORK/deep-native.out")" ] \
        && [ "$(filt_out "$WORK/deep-eager.out")" = "$(filt_out "$WORK/deep-native.out")" ]; then ok=1; else ok=0; fi
    result deep-recursion $ok "D $D, statuses native $(st deep-native) lazy $(st deep-lazy) eager $(st deep-eager)"
    run over-jit "$R" -O2 "$DEEP" -- $((2 * D))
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
            gc1) run $t env ECO_HEAP_CONFIG="$NURSERY" "$R" -O2 "$CHURN" ;;
            gc2) run $t env ECO_HEAP_CONFIG="$NURSERY" "$R" -O2 --eager "$CHURN" ;;
            gc3) run $t env ECO_HEAP_CONFIG="$NURSERY" "$R" -O2 --jit-threads=1 "$CHURN" ;;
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
        run gc-spec env ECO_HEAP_CONFIG="$NURSERY" "$R" -O2 --speculate=plan --jit-threads=4 "$CHURN"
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
    { rc=0; "$R" -O2 "$PIPE" 2> /dev/null || rc=$?; echo $rc > "$WORK/pj.rc"; } | head -c 0
    { rc=0; "$WORK/PipeRun.exe" 2> /dev/null || rc=$?; echo $rc > "$WORK/pn.rc"; } | head -c 0
    pj=$(cat "$WORK/pj.rc"); pn=$(cat "$WORK/pn.rc")
    result pipe-closed "$([ "$pj" = "$pn" ] && [ "$pj" != 141 ] && echo 1 || echo 0)" "statuses eco-run $pj native $pn"
else
    result pipe-closed 0 "PipeRun did not compile or lower"
fi

# ========== Heap configuration, input deletion ==========

if have "$HELLO"; then
    F=$(ready bad-heap-config)
    run bad-heap-config env ECO_GC_THREAD=9 "$R" -O2 --ready-file="$F" "$HELLO"
    result bad-heap-config "$([ "$(st bad-heap-config)" = 125 ] && grep -q '^eco-run: invalid heap configuration' "$WORK/bad-heap-config.err" \
        && ! is_ready "$F" && [ ! -s "$WORK/bad-heap-config.out" ] && echo 1 || echo 0)" "status $(st bad-heap-config)"

    cp "$HELLO" "$WORK/del.mlir"
    run delete-input env ECO_LOWERING_STATS_CSV="$WORK/del.csv" "$R" -O2 --report-lowering --delete-input "$WORK/del.mlir"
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
run delete-input-after-read "$R" -O2 --delete-input "$WORK/bad.mlir"
result delete-input-after-read "$([ "$(st delete-input-after-read)" = 125 ] && [ ! -e "$WORK/bad.mlir" ] && echo 1 || echo 0)" \
    "status $(st delete-input-after-read)"

# ========== The lowering report at exit ==========

# The 21 "eco-run: " rows (01's sixteen, 06's five), no more and no fewer.
cat > "$WORK/report-rows.exp" <<'EOF'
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
eco-run: units
eco-run: units lowered after main
eco-run: units lowered before main
EOF
title_count() { grep -c '=== eco-run lowering stats ===' "$WORK/$1.err" || true; }
if have "$HELLO"; then
    run report-lowering env ECO_LOWERING_STATS_CSV="$WORK/r.csv" "$R" -O2 --report-lowering "$HELLO"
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

    run report-lowering-eager env ECO_LOWERING_STATS_CSV="$WORK/e.csv" "$R" -O2 --eager --report-lowering "$HELLO"
    ok=1; why=
    [ "$(st report-lowering-eager)" = 0 ] || { ok=0; why="$why status"; }
    for row in 'eco-run: units lowered after main' 'eco-run: lazy pauses' 'eco-run: lazy' 'eco-run: speculation' \
               'eco-run: speculative units lowered'; do
        [ "$(csv_calls "$WORK/e.csv" "$row")" = 0 ] || { ok=0; why="$why '$row'=$(csv_calls "$WORK/e.csv" "$row")"; }
    done
    [ "$(csv_calls "$WORK/e.csv" 'eco-run: units lowered before main')" = "$(csv_calls "$WORK/e.csv" 'eco-run: units')" ] \
        || { ok=0; why="$why before!=units"; }
    result report-lowering-eager $ok "failed:$why"

    run report-lowering-env env ECO_RUN_REPORT_LOWERING=1 "$R" -O2 "$HELLO"
    result report-lowering-env "$([ "$(st report-lowering-env)" = 0 ] && [ "$(title_count report-lowering-env)" = 1 ] && echo 1 || echo 0)" \
        "status $(st report-lowering-env), titles $(title_count report-lowering-env)"
else
    for c in report-lowering report-lowering-eager report-lowering-env; do result $c 0 "HelloRun did not compile"; done
fi
if have "$EXITP"; then
    run report-lowering-exit "$R" -O2 --report-lowering "$EXITP" -- now 4
    result report-lowering-exit "$([ "$(st report-lowering-exit)" = 4 ] && [ "$(title_count report-lowering-exit)" = 1 ] && echo 1 || echo 0)" \
        "status $(st report-lowering-exit), titles $(title_count report-lowering-exit)"
else
    result report-lowering-exit 0 "ExitRun did not compile"
fi
run report-lowering-early-failure "$R" -O2 --report-lowering "$M/invalid_syntax.mlir"
result report-lowering-early-failure "$([ "$(st report-lowering-early-failure)" = 125 ] && [ "$(title_count report-lowering-early-failure)" = 0 ] && echo 1 || echo 0)" \
    "status $(st report-lowering-early-failure)"

# ========== Verbose and quiet ==========

if have "$HELLO"; then
    run verbose "$R" -O2 --verbose "$HELLO"
    ok=1; why=
    [ "$(st verbose)" = 0 ] || { ok=0; why="$why status"; }
    for p in 'eco-run: preparing' 'eco-run: lazy: ' 'eco-run: prepared' 'eco-run: speculate: ' \
             'eco-run: JIT linker: ' 'eco-run: guest main after' 'eco-run: lowered '; do
        grep -q "^$p" "$WORK/verbose.err" || { ok=0; why="$why '$p'"; }
    done
    grep -q '^eco-run: JIT session error' "$WORK/verbose.err" && { ok=0; why="$why session-error"; }
    result verbose $ok "failed:$why"
    run quiet "$R" -O2 "$HELLO"
    result quiet "$([ "$(st quiet)" = 0 ] && [ -z "$(filt_err "$WORK/quiet.err")" ] && echo 1 || echo 0)" \
        "status $(st quiet), stderr '$(filt_err "$WORK/quiet.err" | head -1)'"
else
    result verbose 0 "HelloRun did not compile"
    result quiet 0 "HelloRun did not compile"
fi

# ========== A kernel eco itself does not link (03 H4) ==========

if have "$WORK/HttpServerMethodsTest.mlir"; then
    PORT=$(python3 -c 'import socket; s = socket.socket(); s.bind(("127.0.0.1", 0)); print(s.getsockname()[1])')
    run http-server-kernel env ECO_TEST_PORT="$PORT" "$R" -O2 "$WORK/HttpServerMethodsTest.mlir"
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
run linker-probe "$R" -O2 --verbose "$M/exit_code.mlir"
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
skip() { echo "SKIP eco-run/$1: $2"; }
# first_err <tag>: the first stderr line that is not a [gc-stats] line
first_err() { filt_err "$WORK/$1.err" | head -1; }
# in_order <file> <pattern>...: each pattern matches a line after the previous one's
in_order() { f=$1; shift; awk -v pats="$(printf '%s\n' "$@")" 'BEGIN { n = split(pats, p, "\n") }
    i < n && $0 ~ p[i + 1] { i++ } END { exit !(i == n) }' "$f"; }
# gdb_crash <tag> <gdb commands...> -- <command>: runs the command under gdb, which delivers
# SIGSEGV when it stops and passes on the signal the report re-raises (it must not stop at it)
gdb_crash() { tag=$1; shift; set -- -q -batch "$@"; rc=0
    timeout 300 gdb "$@" > "$WORK/$tag.out" 2>&1 < /dev/null || rc=$?; echo $rc > "$WORK/$tag.rc"; }
gdb_terminated() { grep -q 'Program terminated with signal SIGSEGV' "$WORK/$1.out"; }
CN="$M/crash_null.mlir"

if [ "$OS" = Linux ] || [ "$OS" = Darwin ]; then
    run_pid perf-map env ECO_RUN_PERF_MAP=1 "$R" -O2 "$M/exit_code.mlir"
    PM="/tmp/perf-$pid.map"
    ok=0
    if [ "$(st perf-map)" = 37 ] && [ -f "$PM" ] && grep -qE '^[0-9a-f]+ [0-9a-f]+ eco_main$' "$PM" \
        && grep -qE ' __eco_body\.eco_main$' "$PM" && ! grep -qvE '^[0-9a-f]+ [0-9a-f]+ .+$' "$PM"; then ok=1; fi
    result perf-map $ok "status $(st perf-map), map $( [ -f "$PM" ] && wc -l < "$PM" || echo missing)"
    rm -f "$PM"
    run_pid perf-map-off "$R" -O2 "$M/exit_code.mlir"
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
    run_pid perf-map-lazy env ECO_RUN_CRASH_REPORT=0 ECO_RUN_PERF_MAP=1 ECO_JIT_UNIT_MAX_OPS=$UMIN "$R" -O0 "$CN"
    PM="/tmp/perf-$pid.map"
    result perf-map-lazy "$(segv_ok "$(st perf-map-lazy)" && grep -qE ' __eco_body\.Crash_outer$' "$PM" \
        && grep -qE ' __eco_body\.Crash_null$' "$PM" && echo 1 || echo 0)" "status $(st perf-map-lazy)"
    rm -f "$PM"
else
    skip perf-map-lazy "not Linux or eager platform"
fi
if [ "$OS" = Linux ] && [ $JITLINK = 1 ]; then
    rm -rf "$WORK/jd"
    run_pid jitdump env ECO_RUN_JITDUMP=1 JITDUMPDIR="$WORK/jd" "$R" -O2 "$M/exit_code.mlir"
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
    run jitdump-rtdyld-warns env ECO_JIT_LINKER=rtdyld ECO_RUN_JITDUMP=1 "$R" -O2 "$M/exit_code.mlir"
elif [ "$OS" = Linux ]; then
    skip jitdump "RuntimeDyld"; skip jitdump-fsize "RuntimeDyld"
    run jitdump-rtdyld-warns env ECO_RUN_JITDUMP=1 "$R" -O2 "$M/exit_code.mlir"
fi
if [ "$OS" = Linux ]; then
    result jitdump-rtdyld-warns "$([ "$(st jitdump-rtdyld-warns)" = 37 ] \
        && [ "$(grep -c 'needs the JITLink linker' "$WORK/jitdump-rtdyld-warns.err")" = 1 ] && echo 1 || echo 0)" \
        "status $(st jitdump-rtdyld-warns)"
else
    skip jitdump "not Linux"; skip jitdump-fsize "not Linux"; skip jitdump-rtdyld-warns "not Linux"
fi

if [ "$OS" = Linux ] || [ "$OS" = Darwin ]; then
    run crash-null "$R" -O0 "$CN"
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
    run crash-null-all-fp env ECO_FP_LEAF=0 "$R" -O0 "$CN"
    result crash-null-all-fp "$(all_fp crash-null-all-fp && echo 1 || echo 0)" "status $(st crash-null-all-fp), $(first_err crash-null-all-fp)"
    run crash-null-eager env ECO_FP_LEAF=0 "$R" --eager -O0 "$CN"
    result crash-null-eager "$(all_fp crash-null-eager && echo 1 || echo 0)" "status $(st crash-null-eager), $(first_err crash-null-eager)"
    if [ $LAZY = 1 ]; then
        run crash-null-stubs env ECO_FP_LEAF=0 ECO_JIT_UNIT_MAX_OPS=$UMIN "$R" -O0 "$CN"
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
        "$R" -O2 --ready-file="$F" "$SLEEP" > "$WORK/crash-sent-signal.out" 2> "$WORK/crash-sent-signal.err" & pid=$!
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
        run crash-overflow "$R" -O2 "$DEEP" -- $((2 * D))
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
    run crash-long-name env ECO_FP_LEAF=0 "$R" -O0 "$WORK/crash_long.mlir"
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
            run_pid crash-null-cached env ECO_FP_LEAF=0 ECO_JIT_UNIT_MAX_OPS=$UMIN ECO_RUN_PERF_MAP=1 \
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
    gdb_crash crash-in-resolver -ex "$NOSPEC" -ex "$UNITS" -ex 'break *eco_jit_resolve' -ex run -ex delete \
        -ex "$PASSSEGV" -ex 'signal SIGSEGV' --args "$R" -O0 "$CN"
    ok=1; why=
    grep '^eco-run: ' "$WORK/crash-in-resolver.out" | head -1 | grep -q '^eco-run: crash_null: fatal signal 11 (SIGSEGV)' || { ok=0; why="$why first"; }
    in_order "$WORK/crash-in-resolver.out" '#0 0x[0-9a-f]+ eco_jit_resolve\+0x[0-9a-f]+ \[eco-run, nearest export\]$' \
        '#1 0x[0-9a-f]+ __eco_jit_resolver\+0x[0-9a-f]+ \[eco-run, nearest export\]$' \
        ' __eco_body\.eco_main\+0x[0-9a-f]+ \[jit\]$' || { ok=0; why="$why frames"; }
    gdb_terminated crash-in-resolver || { ok=0; why="$why not-terminated"; }
    result crash-in-resolver $ok "failed:$why"

    gdb_crash crash-compile-thread -ex "$NOSPEC" -ex "$UNITS" -ex 'break eco_jit_resolve' -ex run -ex delete \
        -ex "break $LOWER_FN" -ex continue -ex delete -ex "$PASSSEGV" -ex 'signal SIGSEGV' --args "$R" -O0 "$CN"
    l=$(grep '^eco-run: ' "$WORK/crash-compile-thread.out" | head -1)
    result crash-compile-thread "$(echo "$l" | grep -q '^eco-run: internal error: fatal signal 11 (SIGSEGV) on a JIT compile thread while lowering' \
        && echo "$l" | grep -q Crash_outer && ! echo "$l" | grep -q ' (speculative)' && gdb_terminated crash-compile-thread && echo 1 || echo 0)" "first '$l'"

    if have "$SLEEP"; then
        gdb_crash crash-compile-thread-speculative -ex "break $LOWER_FN if $SPEC_COND" -ex run -ex delete -ex "$PASSSEGV" \
            -ex 'signal SIGSEGV' --args "$R" -O2 --speculate=plan --jit-threads=2 "$SLEEP"
        l=$(grep '^eco-run: ' "$WORK/crash-compile-thread-speculative.out" | head -1)
        result crash-compile-thread-speculative "$(echo "$l" | grep -q '^eco-run: internal error: fatal signal 11 (SIGSEGV) on a JIT compile thread while lowering .* (speculative)$' \
            && gdb_terminated crash-compile-thread-speculative && echo 1 || echo 0)" "first '$l'"
        # The call runs with the scheduler locked: otherwise the other compile thread runs during it and
        # can stop the process mid-call (the parked note is then never written).
        gdb_crash crash-parked-listed -ex "break $LOWER_FN if $SPEC_COND" -ex run -ex delete \
            -ex 'set scheduler-locking on' -ex 'call (void)eco::run::noteCrashReporterParked("injected")' \
            -ex 'set scheduler-locking off' -ex "$PASSSEGV" -ex 'signal SIGSEGV' \
            --args "$R" -O2 --speculate=plan --jit-threads=2 "$SLEEP"
        result crash-parked-listed "$(in_order "$WORK/crash-parked-listed.out" ' on a JIT compile thread while lowering .* \(speculative\)$' \
            '^eco-run: compile thread [0-9]+: parked after LLVM error: injected \(while lowering .*, speculative\)$' \
            && gdb_terminated crash-parked-listed && echo 1 || echo 0)" \
            "$(grep -E '^eco-run: |^(warning|Error|No symbol|Cannot|The program)' "$WORK/crash-parked-listed.out" | tr '\n' '|')"
    else
        result crash-compile-thread-speculative 0 "SleepRun did not compile"
        result crash-parked-listed 0 "SleepRun did not compile"
    fi
else
    for c in crash-in-resolver crash-compile-thread crash-compile-thread-speculative crash-parked-listed; do
        skip $c "not Linux, eager platform or no gdb"
    done
fi

if [ "$OS" = Linux ] && [ $JITLINK = 1 ] && [ $GDB = 1 ]; then
    timeout 300 gdb -q -batch -ex run -ex bt --args "$R" -O0 "$CN" > "$WORK/gdb-names.out" 2>&1 < /dev/null || true
    l=$(grep -m1 '^#0' "$WORK/gdb-names.out" || true)
    result gdb-names "$(echo "$l" | grep -q Crash_null && echo 1 || echo 0)" "'$l'"
    timeout 300 gdb -q -batch -ex 'set environment ECO_RUN_DEBUGGER=0' -ex run -ex bt --args "$R" -O0 "$CN" \
        > "$WORK/gdb-names-off.out" 2>&1 < /dev/null || true
    l=$(grep -m1 '^#0' "$WORK/gdb-names-off.out" || true)
    result gdb-names-off "$(echo "$l" | grep -qF '??' && ! echo "$l" | grep -q Crash_null && echo 1 || echo 0)" "'$l'"
else
    skip gdb-names "not Linux, RuntimeDyld or no gdb"; skip gdb-names-off "not Linux, RuntimeDyld or no gdb"
fi

VB="$BUILD/compiler/version/Compiler/Elm/Version_Build.elm"
want=$(awk '/^userFacing =/ { getline; gsub(/[ "]/, ""); print }' "$VB" 2>/dev/null || true)
result version-matches-eco "$([ -n "$want" ] && [ "$(head -1 "$WORK/version.out")" = "eco-run $want" ] && echo 1 || echo 0)" \
    "'$(head -1 "$WORK/version.out")' against '$want'"

ok=1; why=
for w in ECO_RUN_PERF_MAP ECO_RUN_JITDUMP ECO_RUN_DEBUGGER ECO_RUN_CRASH_REPORT ECO_RUN_CODE_SLAB_MB \
         ECO_RUN_UNIT_LOG ECO_RUN_SPECULATE ECO_JIT_UNIT_MAX_OPS ECO_JIT_EAGER --eager --jit-threads \
         --speculate ECO_JIT_LINKER docs/eco-run.md; do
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
    --mlir "$M" --tool "$CACHE_TOOL" > "$WORK/cache-tests.log" 2>&1 || cache_rc=$?
cat "$WORK/cache-tests.log"
cache_cases=$(grep -cE '^(PASS|FAIL) eco-run/cache-' "$WORK/cache-tests.log" || true)
cases=$((cases + cache_cases))
failed=$((failed + cache_rc))

echo "eco-run: $cases cases, $failed failed"
[ $failed = 0 ]
