#!/bin/bash
# check-order-shuffle.sh — the order-shuffle gate (plans/incremental-front-end-03-order-free-output.md, step B1).
#
#   usage: check-order-shuffle.sh [<repo-root> [<build-dir>]]
#
# The front end hands out SpecIds and closure numbers in discovery order, so an edit anywhere renumbers specs
# and closures it did not touch. The test switch `test.shuffle` (Compiler.Monomorphize.Shuffle) renumbers SpecIds
# and closures with a permutation drawn from a seed right after monomorphization, and gives code generation's
# lambda queue a drawn order. Output must not depend on the seed, not even in the order of top-level ops (part 04
# step C1 emits them in a canonical unit order): this script compiles each program to MLIR text (`--text-mlir`)
# under seed 0 and under each seed of SHUFFLE_SEEDS, and compares each with seed 0 op by op and then in order
# (test/scripts/order-shuffle-compare.py, which names the plan step meant to remove each class of difference).
#
# Programs: every program of the E2E suites (test/*/src/*.elm with an elm.json beside src; not
# elm-compile-errors), compiled as the E2E tests compile them (`--optimize --debug`), plus, with
# SHUFFLE_SELF=1, the compiler itself (compiler/src/Terminal/Main.elm, `--optimize`, from
# <build-dir>/compiler/build-kernel; needs a native eco: about 1 minute and 8 GB per seed). A program that
# does not compile under seed 0 is skipped and counted.
#
# Environment:
#   SHUFFLE_ECO     a native `eco` to compile with (fast); default Stage 1 (compiler/bin/index.js under node
#                   with <build-dir>/compiler/build-xhr/bin/guida.js)
#   SHUFFLE_SEEDS   seeds compared with 0 (default "1 2")
#   SHUFFLE_FILTER  a grep -E pattern on "<suite> <Name>" to run a subset (default all)
#   SHUFFLE_SELF    1 to add the self-compile (default 0); SHUFFLE_E2E=0 to leave out the E2E programs
#   SHUFFLE_ALLOW   comma-separated classes tolerated (default none)
#   SHUFFLE_SOLVER  1 to set `test.shuffleSolver` as well (default 0): the solver then also takes its work
#                   items in a drawn order (step B4), so member ids and its other internal orders change. Its
#                   result still depends on that order (plans/incremental-front-end-05-skip-global-phase.md
#                   M7), so this is a probe that reports those differences, not part of the gate
#   SHUFFLE_OUT     work directory (default <build-dir>/test/order-shuffle; emptied first)
#   JOBS            parallel compiles (default 6)
#
# Prints the class counts over all programs; exit 0 iff no difference outside SHUFFLE_ALLOW.
# Local only: not part of `check` or `full` (CMake target `order-shuffle`).
set -u

ROOT=$(cd "${1:-$(dirname "$0")/../..}" && pwd)
BUILD=$(cd "${2:-$ROOT/build}" && pwd)
OUT=${SHUFFLE_OUT:-$BUILD/test/order-shuffle}
SEEDS=${SHUFFLE_SEEDS:-"1 2"}
JOBS=${JOBS:-6}
CMP=$ROOT/test/scripts/order-shuffle-compare.py

# The settings under test come only from this script.
for v in $(env | sed -n 's/^\(ECO_[A-Za-z0-9_]*\)=.*/\1/p'); do
    [ "$v" = ECO_HOME ] || unset "$v"
done

if [ -d "$OUT" ]; then
    mv "$OUT" "$OUT.old.$$" && rm -rf "$OUT.old.$$"
fi
mkdir -p "$OUT/cfg"
for s in $SEEDS; do
    if [ "${SHUFFLE_SOLVER:-0}" = 1 ]; then
        echo "{ \"test\": { \"shuffle\": $s, \"shuffleSolver\": true } }" > "$OUT/cfg/shuf$s.json"
    else
        echo "{ \"test\": { \"shuffle\": $s } }" > "$OUT/cfg/shuf$s.json"
    fi
done

if [ -n "${SHUFFLE_ECO:-}" ]; then
    COMPILER="\"$SHUFFLE_ECO\""
else
    # The E2E tests' big-stack wrapper (test/NodeBigStack.hpp).
    COMPILER="env GUIDA_JS_PATH=\"$BUILD/compiler/build-xhr/bin/guida.js\" sh -c 'ulimit -s unlimited 2>/dev/null || ulimit -s \"\$(ulimit -H -s)\" 2>/dev/null; s=\$(ulimit -s); k=500000; if [ \"\$s\" != unlimited ] && [ \$((s / 10 * 9)) -lt \$k ]; then k=\$((s / 10 * 9)); fi; exec node --stack-size=\$k \"\$@\"' sh \"$ROOT/compiler/bin/index.js\""
fi
PKGS="--local-package eco/kernel=$ROOT/eco-kernel --local-package eco/system=$ROOT/system-kernel --local-package eco/experimental=$ROOT/experimental-kernel"

# Compiles one E2E program under seed 0 and every seed; prints OK or SKIP.
one() {
    local suite=$1 prog=$2 s out cfg
    for s in 0 $SEEDS; do
        out=$OUT/e2e/$suite/${prog%.elm}.s$s.mlir
        cfg=""; [ "$s" != 0 ] && cfg="--config $OUT/cfg/shuf$s.json"
        if ! ( cd "$ROOT/test/$suite" && ulimit -c 0 && eval timeout 600 $COMPILER make "src/$prog" --optimize --debug --text-mlir \
                 $cfg $PKGS --builddir=order-shuffle-s$s "--output=$out" ) > "$out.log" 2>&1; then
            rm -f "$out"
            echo "SKIP $suite/$prog seed $s"
            return
        fi
        rm -f "$out.log"
    done
    echo "OK $suite/$prog"
}
export -f one
export OUT SEEDS ROOT COMPILER PKGS

status=0
if [ "${SHUFFLE_E2E:-1}" != 0 ]; then
    for d in "$ROOT"/test/*/; do
        suite=$(basename "$d")
        [ "$suite" = elm-compile-errors ] && continue
        [ -f "$d/elm.json" ] && [ -d "$d/src" ] || continue
        mkdir -p "$OUT/e2e/$suite"
        for f in "$d"/src/*.elm; do
            [ -f "$f" ] && echo "$suite $(basename "$f" .elm)"
        done
    done | grep -E "${SHUFFLE_FILTER:-.}" | sed 's/$/.elm/' | xargs -P "$JOBS" -n 2 bash -c 'one "$0" "$1"' > "$OUT/compile.txt" 2>&1
    echo "E2E programs: $(grep -c '^OK' "$OUT/compile.txt") compiled under every seed, $(grep -c '^SKIP' "$OUT/compile.txt") skipped"
    # The per-suite build directories are scratch.
    for d in "$ROOT"/test/*/eco-stuff/*/; do
        for s in 0 $SEEDS; do
            [ -d "$d/order-shuffle-s$s" ] && mv "$d/order-shuffle-s$s" "$OUT/builddir.$(basename "$(dirname "$(dirname "$d")")").s$s"
        done
    done
    : > "$OUT/diffs.tsv"
    for base in "$OUT"/e2e/*/*.s0.mlir; do
        [ -f "$base" ] || continue
        others=""
        for s in $SEEDS; do
            o=${base%.s0.mlir}.s$s.mlir
            [ -f "$o" ] && others="$others $o"
        done
        [ -n "$others" ] || continue
        python3 "$CMP" --allow "${SHUFFLE_ALLOW:-}" --list "$OUT/diffs.tsv" "$base" $others > /dev/null || status=1
    done
fi

if [ "${SHUFFLE_SELF:-0}" = 1 ]; then
    if [ -z "${SHUFFLE_ECO:-}" ]; then
        echo "SHUFFLE_SELF=1 needs SHUFFLE_ECO (a native eco)"
        exit 2
    fi
    mkdir -p "$OUT/self"
    BK=$BUILD/compiler/build-kernel
    for s in 0 $SEEDS; do
        cfg=""; [ "$s" != 0 ] && cfg="--config $OUT/cfg/shuf$s.json"
        if ! ( cd "$BK" && ulimit -c 0 && "$SHUFFLE_ECO" make --optimize --text-mlir $cfg --builddir=order-shuffle-s$s \
                 --kernel-package eco/compiler --local-package eco/kernel="$ROOT/eco-kernel" --local-package eco/system="$ROOT/system-kernel" \
                 --output="$OUT/self/self.s$s.mlir" "$ROOT/compiler/src/Terminal/Main.elm" ) > "$OUT/self/self.s$s.log" 2>&1; then
            echo "self-compile failed under seed $s (see $OUT/self/self.s$s.log)"
            exit 2
        fi
        [ -d "$BK/eco-stuff" ] && for d in "$BK"/eco-stuff/*/order-shuffle-s$s; do [ -d "$d" ] && mv "$d" "$OUT/self/builddir.s$s"; done
    done
    others=""
    for s in $SEEDS; do others="$others $OUT/self/self.s$s.mlir"; done
    python3 "$CMP" --allow "${SHUFFLE_ALLOW:-}" --list "$OUT/diffs.tsv" --show 5 "$OUT/self/self.s0.mlir" $others || status=1
fi

echo "differences by class (all programs and seeds; allowed: ${SHUFFLE_ALLOW:-none}):"
cut -f4 "$OUT/diffs.tsv" | sort | uniq -c | sort -rn
echo "programs with a difference: $(cut -f1 "$OUT/diffs.tsv" | sort -u | grep -c .)"
[ $status = 0 ] && echo "order-shuffle: PASS" || echo "order-shuffle: FAIL"
exit $status
