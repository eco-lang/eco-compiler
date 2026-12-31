#!/bin/bash
# check-loop.sh — the gate of the solver's work loop (plans/incremental-front-end-05-skip-global-phase.md, steps R1-R3 and S1).
#
#   usage: check-loop.sh [<repo-root> [<build-dir>]]
#
# Compiles each program with `test.loopCheck` (Compiler.Monomorphize.Solver.LoopCheck), a bitmask:
#
#   1  edges          the specs marked from the roots along the demands each translation logged, before the settle
#                     passes and the merge, are the specs the loop's nodes reach
#   2  alone          each spec translated again in a state that has translated nothing, given only its filing key,
#                     gives the same node, demands and writes
#   4  contributions  every table the steps after the loop read is the union of what each live spec contributes,
#                     and stays so when specs are taken out and put back
#  16  trace          check 2 with every read of the program checked: a read that the spec's record does not name
#                     (Compiler.Monomorphize.Solver.ReadSet) stops the compiler, so the program fails here
#  64  hidden nodes   the steps from the settle passes to the names give the same results when they may not read two
#                     thirds of the nodes, and the inliner rewrites each spec to the same node when it may read no
#                     more of the others than their summaries and the bodies it copied
# 256  layouts        code generation reads the layout of a custom type (Compiler.GenerateMlir.Layouts) only where the key of
#                     the unit it generates covers it (CGEN_118): any other read stops the compiler, so the program fails here
#
# 512  reads         code generation reads of other specializations only what the slice of the unit asks for (CGEN_124): each unit is
#                     generated from tables with nothing else in them, and any other read stops the compiler, so the program fails here
#
# A read that is never checked would pass, so with 256 or 512 in the mask one more program is compiled, LOOP_FAULT, with a
# fault for each: the types named `Maybe` are taken out of what may be read (bit 8 of `test.inject`), or all signatures (bit 16).
# The compiler must stop on it.
#
# The compiler counts what differs on the NAMES line of `--stats` (`lc...`) and writes its rows to
# `test.loopDump`; test/scripts/check-loop.py marks again from those rows and requires every count of a
# difference to be 0. Each program is compiled in the default work order and once per seed of LOOP_SEEDS, with
# `test.shuffleSolver` (see check-order-shuffle.sh for what the seeds do).
#
# Environment:
#   LOOP_ECO      a native `eco` to compile with (required: Stage 1 under node is too slow for the self-compile
#                 and is not worth it for the rest)
#   LOOP_SEEDS    the seeds (default "0 1 51 1001 1003"; 0 is the default order)
#   LOOP_CHECKS   the mask (default 855, the checks above)
#   LOOP_MODE     optimized (default: `--optimize --debug`) or dev (neither: development mode, lambda sets off); the
#                 self-compile is always optimized
#   LOOP_FILTER   a grep -E pattern on "<suite> <Name>" to run a subset (default all)
#   LOOP_SELF     1 to add the self-compile (default 0; about 2 to 4 minutes and 10 GB per seed); LOOP_E2E=0 to leave
#                 out the E2E programs
#   LOOP_SAMPLE   how many specs check 2 takes in the self-compile (default 0, all) and check 4 takes out
#   LOOP_OUT      work directory (default <build-dir>/test/loop-check; an existing one is moved aside)
#   LOOP_FAULT    the program for the fault, "<suite> <Name>" (default "elm NullableMaybeFlowTest"); it uses List.filterMap
#   JOBS          parallel compiles (default 6)
#
# Exit 0 iff every program that compiles by default compiled under every seed and every difference count is 0.
# Local only: not part of `check` or `full` (CMake target `loop-check`).
set -u

ROOT=$(cd "${1:-$(dirname "$0")/../..}" && pwd)
BUILD=$(cd "${2:-$ROOT/build}" && pwd)
OUT=${LOOP_OUT:-$BUILD/test/loop-check}
SEEDS=${LOOP_SEEDS:-"0 1 51 1001 1003"}
MASK=${LOOP_CHECKS:-855}
# In the name of every build folder, so that two runs at once do not take each other's.
RUN=$$
MODE=${LOOP_MODE:-optimized}
case $MODE in optimized) FLAGS="--optimize --debug" ;; dev) FLAGS="" ;; *) echo "LOOP_MODE must be optimized or dev"; exit 2 ;; esac
JOBS=${JOBS:-6}
ECO=${LOOP_ECO:-}
[ -x "$ECO" ] || { echo "LOOP_ECO must name a native eco"; exit 2; }

for v in $(env | sed -n 's/^\(ECO_[A-Za-z0-9_]*\)=.*/\1/p'); do
    [ "$v" = ECO_HOME ] || unset "$v"
done

[ -d "$OUT" ] && mv "$OUT" "$OUT.old.$$"
mkdir -p "$OUT"
PKGS="--local-package eco/kernel=$ROOT/eco-kernel --local-package eco/system=$ROOT/system-kernel"

# config <file> <seed> <dump> <sample>
config() {
    local solver=true; [ "$2" = 0 ] && solver=false
    echo "{ \"names\": { \"unitCache\": \"off\", \"specState\": \"off\" }, \"test\": { \"loopCheck\": $MASK, \"loopDump\": \"$3\", \"loopSample\": $4, \"shuffle\": $2, \"shuffleSolver\": $solver } }" > "$1"
}

# counts <log>: the lines of `--stats` that check-loop.py reads.
counts() {
    grep -a -m1 '^NAMES ' "$1"
    grep -a -m1 '^LAYOUTS ' "$1"
    grep -a -m1 '^READS ' "$1"
}

one() {
    local suite=$1 prog=$2 s base
    for s in $SEEDS; do
        base=$OUT/e2e/$suite/$prog.s$s
        config "$base.json" "$s" "$base.rows" 0
        if ! ( cd "$ROOT/test/$suite" && ulimit -c 0 && timeout 600 "$ECO" make "src/$prog.elm" $FLAGS --text-mlir --stats \
                 --config "$base.json" $PKGS --local-package eco/experimental="$ROOT/experimental-kernel" --builddir=loop-check-$RUN-$s \
                 "--output=$base.mlir" ) > "$base.log" 2>&1; then
            # A program that does not compile with the default configuration either is not a program for this gate.
            if ( cd "$ROOT/test/$suite" && ulimit -c 0 && timeout 600 "$ECO" make "src/$prog.elm" $FLAGS --text-mlir \
                     $PKGS --local-package eco/experimental="$ROOT/experimental-kernel" --builddir=loop-check-$RUN-$s \
                     "--output=$base.mlir" ) > "$base.default.log" 2>&1; then
                echo "FAIL $suite/$prog $s $(grep -a -m1 -oE '(read set|layout guard|slice guard): .*' "$base.log")"
            else
                echo "SKIP $suite/$prog"
            fi
            return
        fi
        counts "$base.log" > "$base.stats"
        rm "$base.log" "$base.mlir"
    done
    echo "OK $suite/$prog"
}
export -f one config counts
export OUT SEEDS ROOT ECO PKGS MASK FLAGS RUN

status=0
if [ "${LOOP_E2E:-1}" != 0 ]; then
    for d in "$ROOT"/test/*/; do
        suite=$(basename "$d")
        [ "$suite" = elm-compile-errors ] && continue
        [ -f "$d/elm.json" ] && [ -d "$d/src" ] || continue
        mkdir -p "$OUT/e2e/$suite"
        for f in "$d"/src/*.elm; do
            [ -f "$f" ] && echo "$suite $(basename "$f" .elm)"
        done
    done | grep -E "${LOOP_FILTER:-.}" | xargs -P "$JOBS" -n 2 bash -c 'one "$0" "$1"' > "$OUT/compile.txt" 2>&1
    echo "E2E programs: $(grep -c '^OK' "$OUT/compile.txt") compiled under every seed, $(grep -c '^SKIP' "$OUT/compile.txt") skipped (do not compile)"
    grep '^FAIL' "$OUT/compile.txt" && status=1
    for d in "$ROOT"/test/*/eco-stuff/*/; do
        for s in $SEEDS; do
            [ -d "$d/loop-check-$RUN-$s" ] && mv "$d/loop-check-$RUN-$s" "$OUT/builddir.$(basename "$(dirname "$(dirname "$d")")").$s"
        done
    done
fi

if [ "${LOOP_SELF:-0}" = 1 ]; then
    mkdir -p "$OUT/self"
    BK=${LOOP_SELF_PROJECT:-$BUILD/compiler/build-kernel}
    MAIN=$ROOT/compiler/src/Terminal/Main.elm; [ -n "${LOOP_SELF_PROJECT:-}" ] && MAIN=src/Terminal/Main.elm
    for s in $SEEDS; do
        base=$OUT/self/self.s$s
        config "$base.json" "$s" "$base.rows" "${LOOP_SAMPLE:-0}"
        if ! ( cd "$BK" && ulimit -c 0 && "$ECO" make --optimize --text-mlir --stats --config "$base.json" --builddir=loop-check-$RUN-$s \
                 --kernel-package eco/compiler $PKGS "--output=$base.mlir" "$MAIN" ) > "$base.log" 2>&1; then
            echo "self-compile failed: seed $s (see $base.log)"
            exit 2
        fi
        counts "$base.log" > "$base.stats"
        for d in "$BK"/eco-stuff/*/loop-check-$RUN-$s; do [ -d "$d" ] && mv "$d" "$OUT/self/builddir.$s"; done
    done
fi

# fault <check> <bit of test.inject> <what the compiler must say> <what a pass would mean>
fault() {
    read -r suite prog <<< "${LOOP_FAULT:-elm NullableMaybeFlowTest}"
    base=$OUT/fault.$1.$suite.$prog
    echo "{ \"names\": { \"unitCache\": \"off\", \"specState\": \"off\" }, \"test\": { \"loopCheck\": $1, \"inject\": $2 } }" > "$base.json"
    if ( cd "$ROOT/test/$suite" && ulimit -c 0 && timeout 600 "$ECO" make "src/$prog.elm" $FLAGS --text-mlir --config "$base.json" \
             $PKGS --local-package eco/experimental="$ROOT/experimental-kernel" --builddir=loop-check-$RUN-fault \
             "--output=$base.mlir" ) > "$base.log" 2>&1; then
        echo "FAIL the fault in $suite/$prog was not found: $4"
        status=1
    elif ! grep -a -m1 -oE "$3" "$base.log"; then
        echo "FAIL $suite/$prog stopped, but not on the fault (see $base.log)"
        status=1
    fi
    for d in "$ROOT/test/$suite"/eco-stuff/*/loop-check-$RUN-fault; do [ -d "$d" ] && mv "$d" "$OUT/builddir.fault.$1"; done
}
[ $((MASK & 256)) != 0 ] && fault 256 8 'layout guard: .* reads the layout of [^,]*Maybe.*' "a read of the layout of a Maybe is not checked"
[ $((MASK & 512)) != 0 ] && fault 512 16 'slice guard: .* reads the signature of .*' "a read of a signature is not checked"

python3 "$ROOT/test/scripts/check-loop.py" "$OUT" "$MASK" || status=1
[ $status = 0 ] && echo "loop-check: PASS" || echo "loop-check: FAIL"
exit $status
