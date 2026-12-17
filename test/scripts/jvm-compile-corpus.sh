#!/usr/bin/env bash
# Compiles the JVM backend's candidate E2E tests under the JVM compiler-config profile
# (test/jvm/eco-jvm-profile.json), classifies them into test/jvm/manifest.tsv, and writes the
# op census TSVs under test/jvm/census (plans/jvm-backend-02-profile-and-corpus.md,
# steps 3-7).
#
# Nothing is written under build/test/ or a test source directory. Every compile runs in a shadow
# project under build/test-jvm/<suite>/ (a copy of the suite's elm.json, made once with `cp -p` so
# its mtime matches the source's, and a symlink to its src/), with a private ECO_HOME seeded once
# from ~/.eco/0.3.0. Uses only already-built tools: the Stage-1 JS compiler (guida.js through
# compiler/bin/index.js), ecoc (verification and pretty text) and mlir-opt (generic text). In a tree
# without the native backend (ECO_NATIVE_BACKEND=OFF, preset `jvm`) there is no ecoc, and
# eco-jvmc --emit=eco-mlir does the verification and prints the same pretty text.
#
# Usage: test/scripts/jvm-compile-corpus.sh [step...]
#   setup     create the shadow projects of EVERY test suite (refreshing a shadow elm.json that
#             differs from the source's), the private ECO_HOME and the config variants
#   compile   compile every candidate under the profile          -> corpus/jvm/
#   default   compile every candidate under the default config   -> corpus/default/
#   variants  compile the 30-test sample under each one-switch variant -> corpus/v-*/
#   analyse   classify and take the census (test/jvm/jvm_corpus.py)
#   all       all of the above, in that order (the default)
#   one <suite> <Test> [cfg]   (re)compile one test under the profile (or configs/<cfg>.json,
#             after `setup`) and print where its bytecode and text went
#   suite <suite>...   compile every test of these suites under the profile, only what is stale
#             (delegates to `run-jvm-e2e.js --suite <s> --compile-only`, which owns the compile
#             key; resumable: rerun it after an interruption)
#   e2e | stress       the same for the whole e2e tier (1,919 tests) or the stress tier (115)
#
# The whole target corpus, resumable, at most JOBS (default 8) compiles at once:
#   test/scripts/jvm-compile-corpus.sh e2e
#
# Every output of compile_one is written under a temporary name and renamed into place, the
# .status last, so a concurrent reader never sees a half-written .mlir. Two compiles of the SAME
# test at once are excluded by the runner's per-test lock (run-jvm-e2e.js); `one` takes no lock.
#
# Environment: BUILD (default <repo>/build), JOBS (default 8, the ceiling for this machine),
# FORCE=1 recompiles tests whose output already exists.
set -euo pipefail

REPO="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
BUILD="${BUILD:-$REPO/build}"
OUT="$BUILD/test-jvm"
JOBS="${JOBS:-8}"
FORCE="${FORCE:-0}"
PROFILE="$REPO/test/jvm/eco-jvm-profile.json"
PY="$REPO/test/jvm/jvm_corpus.py"
GUIDA_JS_PATH="${GUIDA_JS_PATH:-$BUILD/compiler/build-xhr/bin/guida.js}"
ECOC="${ECOC:-$BUILD/runtime/src/codegen/ecoc}"
ECO_JVMC="${ECO_JVMC:-$BUILD/runtime/src/codegen/jvm/eco-jvmc}"
MLIR_OPT="${MLIR_OPT:-/opt/llvm-mlir/bin/mlir-opt}"
# The verifier: ecoc, or in a JVM-only tree eco-jvmc (both parse and verify against the eco dialect).
VERIFIER="$ECOC"
if [ ! -e "$ECOC" ] && [ -e "$ECO_JVMC" ]; then VERIFIER="$ECO_JVMC"; fi
export REPO BUILD OUT FORCE GUIDA_JS_PATH ECOC ECO_JVMC VERIFIER MLIR_OPT

for tool in "$GUIDA_JS_PATH" "$VERIFIER" "$MLIR_OPT"; do
    [ -e "$tool" ] || { echo "missing tool: $tool" >&2; exit 1; }
done

# The suites a candidate can come from, and each one's extra compile flags (as the E2E harness
# passes them: test/<suite>/<Name>Test.hpp).
suite_flags() {
    case "$1" in
        eco-kernel|stress-elm) echo "--local-package eco/kernel=$REPO/eco-kernel --local-package eco/system=$REPO/system-kernel" ;;
        eco-system) echo "--local-package eco/system=$REPO/system-kernel --local-package eco/experimental=$REPO/experimental-kernel" ;;
        eco-elm-explorations) echo "--local-package eco/system=$REPO/system-kernel --local-package eco/experimental=$REPO/experimental-kernel --local-package eco/test=$REPO/eco-test/package" ;;
        elm-http|eco-divergence) echo "--local-package eco/system=$REPO/system-kernel" ;;
        *) echo "" ;;
    esac
}
export -f suite_flags

# verify_mlir <in.mlir> <out>: verifies <in.mlir> against the eco dialect and writes its pretty text,
# or the verifier's errors, to <out>. ecoc prints both on stderr; eco-jvmc --emit=eco-mlir prints the
# text on stdout and errors on stderr.
verify_mlir() {
    if [ "$VERIFIER" = "$ECO_JVMC" ]; then
        "$ECO_JVMC" --emit=eco-mlir "$1" > "$2" 2>&1
    else
        "$ECOC" --emit=mlir "$1" > /dev/null 2> "$2"
    fi
}
export -f verify_mlir

# compile_one <cfg> <suite> <test>: compiles one test under configs/<cfg>.json to bytecode, then
# writes generic text (mlir-opt) and pretty text (ecoc --emit=mlir, which also verifies against
# the eco dialect ecoc was built with). <T>.status gets one word: ok, compile-fail or verify-fail.
compile_one() {
    local cfg="$1" suite="$2" t="$3"
    local d="$OUT/corpus/$cfg/$suite"
    mkdir -p "$d"
    if [ "$FORCE" != 1 ] && [ -s "$d/$t.status" ]; then return 0; fi
    local tmp=".$t.tmp.$$.$RANDOM"
    rm -f "$d/$t.status"
    # Only ECO_HOME and the config file decide the settings: every other ECO_* variable from the
    # caller's environment is dropped, since the environment overrides the file.
    local unset_args=()
    while IFS='=' read -r name _; do
        [ "$name" = ECO_HOME ] || unset_args+=(-u "$name")
    done < <(env | grep -E '^ECO_[A-Z0-9_]*=' || true)
    # shellcheck disable=SC2046
    ( cd "$OUT/$suite" && env "${unset_args[@]}" ECO_HOME="$OUT/eco-home" GUIDA_JS_PATH="$GUIDA_JS_PATH" \
        sh -c 'ulimit -s unlimited 2>/dev/null || ulimit -s "$(ulimit -H -s)" 2>/dev/null; s=$(ulimit -s); k=500000; if [ "$s" != unlimited ] && [ $((s / 10 * 9)) -lt $k ]; then k=$((s / 10 * 9)); fi; exec node --stack-size=$k "$@"' sh \
        "$REPO/compiler/bin/index.js" make "src/$t.elm" --optimize --debug --output="$d/$tmp.mlir" --builddir="${cfg}_$t" \
        --config="$OUT/configs/$cfg.json" $(suite_flags "$suite") ) > "$d/$tmp.log" 2>&1 || true
    local status
    if [ ! -s "$d/$tmp.mlir" ]; then
        rm -f "$d/$tmp.mlir" "$d/$t.mlir" "$d/$t.gen.mlir" "$d/$t.ecoc.mlir" "$d/$t.gen.err"
        status=compile-fail
    else
        "$MLIR_OPT" --allow-unregistered-dialect --mlir-print-op-generic "$d/$tmp.mlir" > "$d/$tmp.gen.mlir" 2> "$d/$tmp.gen.err" || true
        if verify_mlir "$d/$tmp.mlir" "$d/$tmp.ecoc.mlir"; then status=ok; else status=verify-fail; fi
        mv -f "$d/$tmp.gen.mlir" "$d/$t.gen.mlir"
        mv -f "$d/$tmp.gen.err" "$d/$t.gen.err"
        mv -f "$d/$tmp.ecoc.mlir" "$d/$t.ecoc.mlir"
        mv -f "$d/$tmp.mlir" "$d/$t.mlir"
    fi
    mv -f "$d/$tmp.log" "$d/$t.log"
    echo "$status" > "$d/$tmp.status"
    mv -f "$d/$tmp.status" "$d/$t.status"
}
export -f compile_one

# compile_list <cfg> <list-file of "suite<TAB>test">: compiles the first test of each suite alone
# (to settle the package and project caches, as the harness does), then the rest JOBS at a time.
compile_list() {
    local cfg="$1" list="$2"
    local suites
    suites=$(cut -f1 "$list" | sort -u)
    for s in $suites; do
        local first
        first=$(awk -F'\t' -v s="$s" '$1==s{print $2; exit}' "$list")
        compile_one "$cfg" "$s" "$first"
    done
    awk -F'\t' '{print $1"\t"$2}' "$list" | \
        xargs -P "$JOBS" -L 1 bash -c 'compile_one "$0" "$1" "$2"' "$cfg"
    echo "compiled $(wc -l < "$list") tests under $cfg:"
    cat "$OUT"/corpus/"$cfg"/*/*.status | sort | uniq -c
}

step_setup() {
    mkdir -p "$OUT/configs"
    if [ ! -d "$OUT/eco-home/0.3.0" ]; then
        mkdir -p "$OUT/eco-home.tmp.$$"
        cp -a "$HOME/.eco/0.3.0" "$OUT/eco-home.tmp.$$/"
        mkdir -p "$OUT/eco-home"
        mv -T "$OUT/eco-home.tmp.$$/0.3.0" "$OUT/eco-home/0.3.0" 2>/dev/null || true
        rm -rf "$OUT/eco-home.tmp.$$"
    fi
    python3 "$PY" candidates > "$OUT/candidates.tsv.$$" && mv -f "$OUT/candidates.tsv.$$" "$OUT/candidates.tsv"
    # A shadow for every suite under test/ with an elm.json and a src/ (as test/CMakeLists.txt makes
    # for ELM_TEST_PACKAGES, plus the suites no native runner registers, so `one` works on them).
    local s
    for s in $(cd "$REPO/test" && for d in */; do d=${d%/}; [ -f "$d/elm.json" ] && [ -d "$d/src" ] && echo "$d"; done); do
        mkdir -p "$OUT/$s"
        # Copy elm.json with its mtime (a fresh mtime makes the compiler redo the project's
        # dependency details on every run); copy again whenever the source's differs.
        if ! cmp -s "$REPO/test/$s/elm.json" "$OUT/$s/elm.json"; then
            cp -p "$REPO/test/$s/elm.json" "$OUT/$s/elm.json.$$" && mv -f "$OUT/$s/elm.json.$$" "$OUT/$s/elm.json"
        fi
        [ -e "$OUT/$s/src" ] || ln -sfn "$REPO/test/$s/src" "$OUT/$s/src"
    done
    python3 "$PY" configs "$OUT/configs"
    echo "candidates: $(wc -l < "$OUT/candidates.tsv")"
}

step_compile() { compile_list jvm "$OUT/candidates.tsv"; }
step_default() { compile_list default "$OUT/candidates.tsv"; }

step_variants() {
    python3 "$PY" sample > "$OUT/sample.tsv"
    for cfgfile in "$OUT"/configs/v-*.json; do
        local cfg
        cfg=$(basename "$cfgfile" .json)
        compile_list "$cfg" "$OUT/sample.tsv"
    done
}

step_analyse() { python3 "$PY" analyse; }

# suite/e2e/stress: the runner compiles (it owns the compile key and the per-test locks).
case "${1:-}" in
    suite|e2e|stress)
        mode="$1"; shift
        args=(--compile-only --compile-jobs "$JOBS" --build-dir "$BUILD" --repo-root "$REPO")
        if [ "$mode" = suite ]; then
            [ $# -ge 1 ] || { echo "usage: $0 suite <suite>..." >&2; exit 2; }
            args+=(--suite "$(IFS=,; echo "$*")")
        else
            args+=(--tier "$mode")
        fi
        exec node "$REPO/test/scripts/run-jvm-e2e.js" "${args[@]}"
        ;;
esac

if [ "${1:-}" = one ]; then
    [ $# -ge 3 ] || { echo "usage: $0 one <suite> <Test> [cfg]" >&2; exit 2; }
    [ -f "$OUT/configs/${4:-jvm}.json" ] && [ -e "$OUT/$2/src" ] || step_setup
    FORCE=1 compile_one "${4:-jvm}" "$2" "$3"
    d="$OUT/corpus/${4:-jvm}/$2"
    echo "$(cat "$d/$3.status"): $d/$3.mlir (bytecode), $d/$3.gen.mlir (generic text), $d/$3.ecoc.mlir (ecoc text), $d/$3.log"
    exit 0
fi

steps=("$@")
[ ${#steps[@]} -gt 0 ] || steps=(all)
for st in "${steps[@]}"; do
    case "$st" in
        setup) step_setup ;;
        compile) step_compile ;;
        default) step_default ;;
        variants) step_variants ;;
        analyse) step_analyse ;;
        all) step_setup; step_compile; step_default; step_variants; step_analyse ;;
        *) echo "unknown step: $st" >&2; exit 2 ;;
    esac
done
