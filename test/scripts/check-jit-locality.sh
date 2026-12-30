#!/bin/bash
# check-jit-locality.sh — the object-level locality gate on its small probes
# (plans/incremental-front-end-03-order-free-output.md, Gates; steps B7 and B8).
#
#   usage: check-jit-locality.sh [<repo-root> [<build-dir>]]
#
# Builds each probe of design_docs/incremental-builds/experiments/object-locality (a source tree
# and edits of it as patches), then runs test/scripts/check-jit-locality.py on it: the base under
# eco-run --eager --optimize on an empty object cache, each edited program on a copy of the warm
# cache, every code-unit miss classified (new, regrouped, own, callee, str#, unexplained). Fails
# when an edit misses a code unit for no allowed reason (str# or unexplained).
#
#   probe-types   Main + 3 modules of 16 functions with Debug, literals, lambdas, Dynamic (part 02's
#                 probe): types-new-record (one record type, one Debug.toString), types-new-literal
#                 (one literal in Main.report)
#   probe-many    the same with 800 generated literal functions (two data slices): many-new-record
#   probe-abi     the AbiCloning probe of blockers-research.md section 3, inlining Lib.runAll and
#                 Lib.sumAll: abi-new-user (a new module using Lib.runAll), abi-reorder-calls (two
#                 calls swapped in Main.report)
#
# The compiler's own edits (names-locality fixtures e1-e6) are run with check-jit-locality.py
# --locality-work on a names-locality work directory; see that script.
#
# Environment:
#   LOCALITY_ECO   a native `eco` to compile with (fast); default Stage 1 (compiler/bin/index.js under node
#                  with <build-dir>/compiler/build-xhr/bin/guida.js)
#   LOCALITY_OUT   work directory (default <build-dir>/test/jit-locality; moved aside first)
#
# About a minute. Local only: not part of `check` or `full` (CMake target `jit-locality`).
set -u

ROOT=$(cd "${1:-$(dirname "$0")/../..}" && pwd)
BUILD=$(cd "${2:-$ROOT/build}" && pwd)
OUT=${LOCALITY_OUT:-$BUILD/test/jit-locality}
PROBES=$ROOT/design_docs/incremental-builds/experiments/object-locality
ERUN=$BUILD/runtime/src/codegen/eco-run
ECOC=$BUILD/runtime/src/codegen/ecoc

for v in $(env | sed -n 's/^\(ECO_[A-Za-z0-9_]*\)=.*/\1/p'); do
    [ "$v" = ECO_HOME ] || unset "$v"
done
stage1() {
    GUIDA_JS_PATH="$BUILD/compiler/build-xhr/bin/guida.js" node --stack-size=65500 "$ROOT/compiler/bin/index.js" "$@"
}
if [ -n "${LOCALITY_ECO:-}" ]; then ECO=$LOCALITY_ECO; else ECO=stage1; fi
for b in "$ERUN" "$ECOC"; do
    [ -x "$b" ] || { echo "check-jit-locality: no $b (set LOCALITY_ECO or build it)"; exit 2; }
done
if [ -d "$OUT" ]; then
    mv "$OUT" "$OUT.old.$$" && rm -rf "$OUT.old.$$"
fi
mkdir -p "$OUT"

# build <probe> <name> [patch]: copy the probe, apply the patch, compile to $OUT/<name>.mlir
build() {
    local probe=$1 name=$2 patch=${3:-} p=$OUT/proj-$2 cfg=""
    mkdir -p "$p"
    cp -r "$PROBES/$probe/src" "$p/src"
    cp "$ROOT/test/eco-system/elm.json" "$p/elm.json"
    [ -f "$PROBES/$probe/config.json" ] && cfg="--config $PROBES/$probe/config.json"
    if [ -n "$patch" ] && ! patch -s -p1 -d "$p" -i "$PROBES/fixtures/$patch.patch"; then
        echo "FAIL $name: the patch does not apply"; return 1
    fi
    # shellcheck disable=SC2086
    ( cd "$p" && ulimit -s unlimited 2>/dev/null; $ECO make src/Main.elm --optimize --debug $cfg \
        --local-package eco/system="$ROOT/system-kernel" \
        --local-package eco/experimental="$ROOT/experimental-kernel" \
        --output="$OUT/$name.mlir" ) > "$OUT/$name.compile" 2>&1 \
        || { echo "FAIL $name: does not compile (see $OUT/$name.compile)"; return 1; }
}

status=0
run() {   # run <probe> <patch>...
    local probe=$1; shift
    build "$probe" "$probe" || { status=1; return; }
    local args=()
    for e in "$@"; do
        build "$probe" "$e" "$e" || { status=1; continue; }
        args+=(--edit "$e=$OUT/$e.mlir")
    done
    echo "== $probe"
    python3 "$ROOT/test/scripts/check-jit-locality.py" --eco-run "$ERUN" --ecoc "$ECOC" \
        --work "$OUT/w-$probe" --base "$OUT/$probe.mlir" "${args[@]}" || status=1
}

run probe-types types-new-record types-new-literal
run probe-many many-new-record
run probe-abi abi-new-user abi-reorder-calls
[ $status = 0 ] && echo "jit-locality: PASS" || echo "jit-locality: FAIL"
exit $status
