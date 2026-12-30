#!/bin/bash
# check-order-shuffle.sh — the order-shuffle gate (plans/incremental-front-end-03-order-free-output.md, step B1).
#
#   usage: check-order-shuffle.sh [<repo-root> [<build-dir>]]
#
# The front end hands out SpecIds, closure numbers and lambda-set member ids in discovery order, so an edit
# anywhere renumbers specs and closures it did not touch. Output must not depend on those numbers, nor on the
# order the monomorphizing solver takes its work items in (MONO_039), not even in the order of top-level ops
# (part 04 step C1 emits them in a canonical unit order). This script compiles each program to MLIR text
# (`--text-mlir`) once with the default configuration and once per variant, and requires the same bytes. Where
# they differ, test/scripts/order-shuffle-compare.py says in what way. The variants are:
#
#   s<seed>  for each seed of SHUFFLE_SEEDS: `test.shuffle` (Compiler.Monomorphize.Shuffle) renumbers SpecIds and
#            closures with a permutation drawn from the seed right after monomorphization and gives code
#            generation's lambda queue a drawn order; `test.shuffleSolver` makes the solver take its work items in a
#            drawn order: seeds 1 to 50 among the first eight pending specs, seeds above 50 among all of them,
#            and 1001, 1002 and 1003 adversarially (Solver.Monomorphize.pickAdversarial).
#   probes   no shuffle, with the probes of Config.TestConfig that must change nothing: `pruneDead`, `freshVars`
#            and every bit of `permutePicks`.
#
# Every variant also runs with `test.staleCheck`, and the solver's counters on the NAMES line of `--stats` that
# stand for work done from a stale demand, for a second translation of a spec, or for a tie broken arbitrarily must
# be 0 (test/scripts/order-shuffle-counters.py; plans/incremental-front-end-05-skip-global-phase.md, step M-1).
#
# Programs: every program of the E2E suites (test/*/src/*.elm with an elm.json beside src; not
# elm-compile-errors), compiled as the E2E tests compile them (`--optimize --debug`), plus, with
# SHUFFLE_SELF=1, the compiler itself (compiler/src/Terminal/Main.elm, `--optimize`, from
# <build-dir>/compiler/build-kernel; needs a native eco: about 1 minute and 8 GB per variant, one at a time).
# A program that does not compile with the default configuration is skipped and counted; one that compiles with
# it and not under a variant fails the gate.
#
# Environment:
#   SHUFFLE_ECO     a native `eco` to compile with (fast); default Stage 1 (compiler/bin/index.js under node
#                   with <build-dir>/compiler/build-xhr/bin/guida.js)
#   SHUFFLE_SEEDS   the seeds (default "1 2 51 1001 1002 1003")
#   SHUFFLE_FILTER  a grep -E pattern on "<suite> <Name>" to run a subset (default all)
#   SHUFFLE_SELF    1 to add the self-compile (default 0); SHUFFLE_E2E=0 to leave out the E2E programs
#   SHUFFLE_ALLOW   comma-separated classes tolerated (default none)
#   SHUFFLE_SOLVER  0 to leave the solver's order alone, so that a seed only renumbers (default 1)
#   SHUFFLE_PROBES  0 to leave out the `probes` variant (default 1)
#   SHUFFLE_OUT     work directory (default <build-dir>/test/order-shuffle; emptied first)
#   SHUFFLE_MODE    optimized (default: `--optimize --debug`) or dev (neither: development mode); the self-compile is
#                   always optimized
#   JOBS            parallel compiles (default 6)
#
# Prints the class counts over all programs; exit 0 iff every variant of every program compiled, no difference
# is outside SHUFFLE_ALLOW and every counter is 0.
# Local only: not part of `check` or `full` (CMake target `order-shuffle`).
set -u

ROOT=$(cd "${1:-$(dirname "$0")/../..}" && pwd)
# In the name of every build folder, so that two runs at once do not take each other's.
RUN=$$
BUILD=$(cd "${2:-$ROOT/build}" && pwd)
OUT=${SHUFFLE_OUT:-$BUILD/test/order-shuffle}
SEEDS=${SHUFFLE_SEEDS:-"1 2 51 1001 1002 1003"}
MODE=${SHUFFLE_MODE:-optimized}
case $MODE in optimized) FLAGS="--optimize --debug" ;; dev) FLAGS="" ;; *) echo "SHUFFLE_MODE must be optimized or dev"; exit 2 ;; esac
JOBS=${JOBS:-6}
CMP=$ROOT/test/scripts/order-shuffle-compare.py
COUNTERS=$ROOT/test/scripts/order-shuffle-counters.py

# The settings under test come only from this script.
for v in $(env | sed -n 's/^\(ECO_[A-Za-z0-9_]*\)=.*/\1/p'); do
    [ "$v" = ECO_HOME ] || unset "$v"
done

if [ -d "$OUT" ]; then
    mv "$OUT" "$OUT.old.$$" && rm -rf "$OUT.old.$$"
fi
mkdir -p "$OUT/cfg"
: > "$OUT/diffs.tsv"
# A unit's cache key does not have the shuffle settings, so with the caches on a shuffled build would take what the one before it made.
CACHES_OFF='"names": { "unitCache": "off", "specState": "off" }'
echo "{ $CACHES_OFF }" > "$OUT/cfg/base.json"
SOLVER=true; [ "${SHUFFLE_SOLVER:-1}" = 0 ] && SOLVER=false
VARIANTS=""
for s in $SEEDS; do
    echo "{ $CACHES_OFF, \"test\": { \"shuffle\": $s, \"shuffleSolver\": $SOLVER, \"staleCheck\": true } }" > "$OUT/cfg/s$s.json"
    VARIANTS="$VARIANTS s$s"
done
if [ "${SHUFFLE_PROBES:-1}" != 0 ]; then
    echo "{ $CACHES_OFF, "'"test": { "staleCheck": true, "pruneDead": true, "freshVars": true, "permutePicks": 15 } }' > "$OUT/cfg/probes.json"
    VARIANTS="$VARIANTS probes"
fi

if [ -n "${SHUFFLE_ECO:-}" ]; then
    COMPILER="\"$SHUFFLE_ECO\""
else
    # The E2E tests' big-stack wrapper (test/NodeBigStack.hpp).
    COMPILER="env GUIDA_JS_PATH=\"$BUILD/compiler/build-xhr/bin/guida.js\" sh -c 'ulimit -s unlimited 2>/dev/null || ulimit -s \"\$(ulimit -H -s)\" 2>/dev/null; s=\$(ulimit -s); k=500000; if [ \"\$s\" != unlimited ] && [ \$((s / 10 * 9)) -lt \$k ]; then k=\$((s / 10 * 9)); fi; exec node --stack-size=\$k \"\$@\"' sh \"$ROOT/compiler/bin/index.js\""
fi
PKGS="--local-package eco/kernel=$ROOT/eco-kernel --local-package eco/system=$ROOT/system-kernel --local-package eco/experimental=$ROOT/experimental-kernel"

# Compiles one E2E program with the default configuration and under every variant; prints OK, SKIP or FAIL.
# <Name>.<variant>.stats keeps the NAMES line; a failed variant's log is kept.
one() {
    local suite=$1 prog=$2 v out cfg
    for v in base $VARIANTS; do
        out=$OUT/e2e/$suite/${prog%.elm}.$v.mlir
        cfg="--config $OUT/cfg/$v.json"
        if ! ( cd "$ROOT/test/$suite" && ulimit -c 0 && eval timeout 600 $COMPILER make "src/$prog" $FLAGS --text-mlir --stats \
                 $cfg $PKGS --builddir=order-shuffle-$RUN-$v "--output=$out" ) > "$out.log" 2>&1; then
            rm -f "$out"
            if [ "$v" = base ]; then echo "SKIP $suite/$prog"; else echo "FAIL $suite/$prog $v"; fi
            return
        fi
        grep -a -m1 '^NAMES ' "$out.log" > "${out%.mlir}.stats"
        rm -f "$out.log"
    done
    echo "OK $suite/$prog"
}
export -f one
export OUT VARIANTS ROOT COMPILER PKGS FLAGS RUN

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
    echo "E2E programs: $(grep -c '^OK' "$OUT/compile.txt") compiled under every variant, $(grep -c '^SKIP' "$OUT/compile.txt") skipped (do not compile by default)"
    if grep '^FAIL' "$OUT/compile.txt"; then status=1; fi
    # The per-suite build directories are scratch.
    for d in "$ROOT"/test/*/eco-stuff/*/; do
        for v in base $VARIANTS; do
            [ -d "$d/order-shuffle-$RUN-$v" ] && mv "$d/order-shuffle-$RUN-$v" "$OUT/builddir.$(basename "$(dirname "$(dirname "$d")")").$v"
        done
    done
    for base in "$OUT"/e2e/*/*.base.mlir; do
        [ -f "$base" ] || continue
        others=""
        for v in $VARIANTS; do
            o=${base%.base.mlir}.$v.mlir
            [ -f "$o" ] && others="$others $o"
        done
        [ -n "$others" ] || continue
        python3 "$CMP" --allow "${SHUFFLE_ALLOW:-}" --list "$OUT/diffs.tsv" "$base" $others > /dev/null || status=1
    done
    find "$OUT/e2e" -name '*.stats' | sort > "$OUT/stats.txt"
    python3 "$COUNTERS" "$OUT/stats.txt" || status=1
fi

if [ "${SHUFFLE_SELF:-0}" = 1 ]; then
    if [ -z "${SHUFFLE_ECO:-}" ]; then
        echo "SHUFFLE_SELF=1 needs SHUFFLE_ECO (a native eco)"
        exit 2
    fi
    mkdir -p "$OUT/self"
    BK=$BUILD/compiler/build-kernel
    for v in base $VARIANTS; do
        cfg="--config $OUT/cfg/$v.json"
        if ! ( cd "$BK" && ulimit -c 0 && "$SHUFFLE_ECO" make --optimize --text-mlir --stats $cfg --builddir=order-shuffle-$RUN-$v \
                 --kernel-package eco/compiler --local-package eco/kernel="$ROOT/eco-kernel" --local-package eco/system="$ROOT/system-kernel" \
                 --output="$OUT/self/self.$v.mlir" "$ROOT/compiler/src/Terminal/Main.elm" ) > "$OUT/self/self.$v.log" 2>&1; then
            echo "self-compile failed: variant $v (see $OUT/self/self.$v.log)"
            exit 2
        fi
        grep -a -m1 '^NAMES ' "$OUT/self/self.$v.log" > "$OUT/self/self.$v.stats"
        [ -d "$BK/eco-stuff" ] && for d in "$BK"/eco-stuff/*/order-shuffle-$RUN-$v; do [ -d "$d" ] && mv "$d" "$OUT/self/builddir.$v"; done
    done
    others=""
    for v in $VARIANTS; do others="$others $OUT/self/self.$v.mlir"; done
    python3 "$CMP" --allow "${SHUFFLE_ALLOW:-}" --list "$OUT/diffs.tsv" --show 5 "$OUT/self/self.base.mlir" $others || status=1
    find "$OUT/self" -name '*.stats' | sort > "$OUT/self/stats.txt"
    python3 "$COUNTERS" "$OUT/self/stats.txt" || status=1
fi

echo "differences by class (all programs and variants; allowed: ${SHUFFLE_ALLOW:-none}):"
cut -f4 "$OUT/diffs.tsv" | sort | uniq -c | sort -rn
echo "programs with a difference: $(cut -f1 "$OUT/diffs.tsv" | sort -u | grep -c .)"
[ $status = 0 ] && echo "order-shuffle: PASS" || echo "order-shuffle: FAIL"
exit $status
