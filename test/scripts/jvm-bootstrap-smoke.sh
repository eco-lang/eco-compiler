#!/usr/bin/env bash
# JVM bootstrap smoke gate (plans/jvm-phase2-09-bootstrap.md, step 3): the JVM-hosted compiler
# (compiler1.jar, the compiler lowered by eco-jvmc) compiles a list of E2E tests, and each output
# must equal the JS-hosted compiler's byte for byte: the MLIR bytecode of a test that compiles, the
# exit status and the report text of a COMPILE-ERROR test. Compiler output is a function of source
# and configuration only (run-mlir-equivalence demands the same of JS and native), so any difference
# is a determinism bug in the JVM host (kernel, runtime or lowering).
#
# Each list entry is compiled once per configuration in CONFIGS: `default` (no --config), a config
# file, or `jar` (`--output=<T>.jar`: the embedded JVM profile, and the compiler's NativeDriver runs
# eco-jvmc, which bundles the runtime; the jars are compared). Default: `default`, the profile file
# test/jvm/eco-jvm-profile.json and `jar`.
#
# Each host has its own shadow projects (<out>/<host>/<suite>: a `cp -p` of the suite's elm.json and
# a link to its src/), its own ECO_HOME (<out>/<host>/eco-home, seeded once from ECO_SEED) and its
# own --builddir per configuration and test, so neither host can read the other's caches; its
# registry.dat is touched before each compile, so no compile refreshes it over the network. The
# environment is cleared (env -i) except HOME, PATH and ECO_HOME. The first test of each suite is
# compiled alone (it settles the package caches), the rest JOBS at a time.
#
# Usage: test/scripts/jvm-bootstrap-smoke.sh [list.tsv]
#   list.tsv   lines "suite<TAB>Test" (default test/jvm/bootstrap-smoke.tsv); a Test whose manifest
#              kind is compile-error is compared by status and report, the others by output bytes
# Environment:
#   ECO_COMPILER_CP  classpath of the JVM-hosted compiler (required): compiler jar + runtime classes,
#                    e.g. build/jvm/eco-runtime.jar:build/compiler/build-jvm/bin/eco-compiler.jar
#   GUIDA_JS_PATH    the JS compiler bundle (default build/compiler/build-xhr/bin/guida.js); it must
#                    be built from the same compiler sources as the jar
#   OUT              work directory (default build/test-jvm/bootstrap-smoke); rerunning reuses its
#                    caches (delete it for a cold run)
#   CONFIGS          space-separated: `default`, `jar` and/or config file paths
#   ECO_JVMC, ECO_JVM_RUNTIME_JAR  what both hosts' NativeDriver.lowerToJar use for `jar` (default
#                    build/runtime/src/codegen/jvm/eco-jvmc and build/jvm/eco-runtime.jar)
#   JOBS             parallel compiles per host (default 4)
#   JAVA             default build/toolchain/jdk/bin/java
#   JVM_OPTS         default "-Xmx3g -Xss16m"
#   ECO_SEED         package cache to seed each ECO_HOME from (default ~/.eco/0.3.0)
# Prints one line per (config, test) and a summary; exits 1 on any difference or failed compile.
if [ -z "${BASH_VERSION:-}" ]; then exec bash "$0" "$@"; fi
set -euo pipefail

REPO="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
BUILD="${BUILD:-$REPO/build}"
LIST="${1:-$REPO/test/jvm/bootstrap-smoke.tsv}"
OUT="${OUT:-$BUILD/test-jvm/bootstrap-smoke}"
CONFIGS="${CONFIGS:-default $REPO/test/jvm/eco-jvm-profile.json jar}"
ECO_JVMC="${ECO_JVMC:-$BUILD/runtime/src/codegen/jvm/eco-jvmc}"
ECO_JVM_RUNTIME_JAR="${ECO_JVM_RUNTIME_JAR:-$BUILD/jvm/eco-runtime.jar}"
JOBS="${JOBS:-4}"
JAVA="${JAVA:-$BUILD/toolchain/jdk/bin/java}"
JVM_OPTS="${JVM_OPTS:--Xmx3g -Xss16m}"
ECO_SEED="${ECO_SEED:-$HOME/.eco/0.3.0}"
GUIDA_JS_PATH="${GUIDA_JS_PATH:-$BUILD/compiler/build-xhr/bin/guida.js}"
MANIFEST="$REPO/test/jvm/manifest.tsv"
: "${ECO_COMPILER_CP:?set ECO_COMPILER_CP to the classpath of the JVM-hosted compiler}"

for f in "$LIST" "$GUIDA_JS_PATH" "$JAVA" "$ECO_SEED"; do
    [ -e "$f" ] || { echo "jvm-bootstrap-smoke: missing $f" >&2; exit 2; }
done
case " $CONFIGS " in
    *" jar "*) for f in "$ECO_JVMC" "$ECO_JVM_RUNTIME_JAR"; do
                   [ -e "$f" ] || { echo "jvm-bootstrap-smoke: missing $f" >&2; exit 2; }
               done ;;
esac
export REPO OUT JAVA JVM_OPTS GUIDA_JS_PATH ECO_COMPILER_CP ECO_JVMC ECO_JVM_RUNTIME_JAR

# The --local-package flags of each suite's native *Test.hpp (as jvm-compile-corpus.sh suite_flags).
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

# compile_one <host> <cfgtag> <cfgfile|default|jar> <suite> <Test>: writes <out>/<host>/res/<cfgtag>/
# <suite>.<Test>.{mlir|jar,log,status}.
compile_one() {
    local host="$1" tag="$2" cfg="$3" suite="$4" t="$5"
    local proj="$OUT/$host/$suite" res="$OUT/$host/res/$tag"
    local base="$res/$suite.$t"
    rm -f "$base.mlir" "$base.jar" "$base.log" "$base.status"
    local cfgarg=() ext=mlir
    case "$cfg" in
        default) ;;
        jar) ext=jar ;;
        *) cfgarg=(--config="$cfg") ;;
    esac
    local cmd
    if [ "$host" = js ]; then
        cmd=(sh -c 'ulimit -s unlimited 2>/dev/null || ulimit -s "$(ulimit -H -s)" 2>/dev/null; s=$(ulimit -s); k=500000; if [ "$s" != unlimited ] && [ $((s / 10 * 9)) -lt $k ]; then k=$((s / 10 * 9)); fi; exec node --stack-size=$k "$@"' sh
             "$REPO/compiler/bin/index.js")
    else
        # shellcheck disable=SC2206
        cmd=("$JAVA" $JVM_OPTS -XX:-DontCompileHugeMethods
             -cp "$ECO_COMPILER_CP" eco.program.Main)
    fi
    local rc=0
    # Hermetic: a registry.dat touched just now is not refreshed (Builder/Deps/Registry.elm `update`,
    # Normal policy: only when older than 30 minutes), so no compile contacts the package server.
    touch "$OUT/$host/eco-home/0.3.0/packages/registry.dat"
    # shellcheck disable=SC2046
    ( cd "$proj" && ulimit -c 0 && env -i HOME="$HOME" PATH="$PATH" ECO_HOME="$OUT/$host/eco-home" \
        GUIDA_JS_PATH="$GUIDA_JS_PATH" ECO_JVMC="$ECO_JVMC" ECO_JVM_RUNTIME_JAR="$ECO_JVM_RUNTIME_JAR" \
        "${cmd[@]}" make "src/$t.elm" --output="$base.$ext" \
        --builddir="${tag}_$t" "${cfgarg[@]}" $(suite_flags "$suite") ) > "$base.log" 2>&1 || rc=$?
    echo "$rc" > "$base.status"
}
export -f compile_one

# The report text of a compile, without what legitimately differs between hosts: the stock-Elm dev
# mode banner (JS only), the registry refresh timing line, and the progress redraws.
report_text() {
    tr '\r' '\n' < "$1" | grep -v -E '^Compiled in DEV mode|^Registry: |^(Verifying dependencies|Compiling)|^ *$|^Dependencies ready!' || true
}

mapfile -t entries < <(grep -v -E '^(#|$)' "$LIST")
suites=$(printf '%s\n' "${entries[@]}" | cut -f1 | sort -u)

for host in js jvm; do
    mkdir -p "$OUT/$host"
    if [ ! -d "$OUT/$host/eco-home/0.3.0" ]; then
        rm -rf "$OUT/$host/eco-home.tmp"
        mkdir -p "$OUT/$host/eco-home.tmp"
        cp -a "$ECO_SEED" "$OUT/$host/eco-home.tmp/0.3.0"
        mv -T "$OUT/$host/eco-home.tmp" "$OUT/$host/eco-home"
    fi
    for s in $suites; do
        mkdir -p "$OUT/$host/$s"
        cmp -s "$REPO/test/$s/elm.json" "$OUT/$host/$s/elm.json" || cp -p "$REPO/test/$s/elm.json" "$OUT/$host/$s/elm.json"
        ln -sfn "$REPO/test/$s/src" "$OUT/$host/$s/src"
    done
done

i=0
for cfg in $CONFIGS; do
    case "$cfg" in default|jar) tag="$cfg" ;; *) tag="cfg$i" ;; esac
    i=$((i + 1))
    for host in js jvm; do
        mkdir -p "$OUT/$host/res/$tag"
        # The first test of each suite alone, then the rest in parallel.
        for s in $suites; do
            first=$(printf '%s\n' "${entries[@]}" | awk -F'\t' -v s="$s" '$1==s{print $2; exit}')
            compile_one "$host" "$tag" "$cfg" "$s" "$first"
        done
        printf '%s\n' "${entries[@]}" | awk -F'\t' '!seen[$1]++{next} {print $1"\t"$2}' |
            while IFS=$'\t' read -r s t; do printf '%s\0%s\0' "$s" "$t"; done |
            xargs -0 -n 2 -P "$JOBS" bash -c 'compile_one "$0" "$1" "$2" "$3" "$4"' "$host" "$tag" "$cfg"
    done
done

pass=0; fail=0
summary="$OUT/summary.tsv"
: > "$summary"
i=0
for cfg in $CONFIGS; do
    case "$cfg" in default|jar) tag="$cfg" ;; *) tag="cfg$i" ;; esac
    i=$((i + 1))
    for e in "${entries[@]}"; do
        IFS=$'\t' read -r s t <<< "$e"
        a="$OUT/js/res/$tag/$s.$t"; b="$OUT/jvm/res/$tag/$s.$t"
        kind=$(awk -F'\t' -v s="$s" -v t="$t" '$1==s && $2==t {print $5; exit}' "$MANIFEST")
        ra=$(cat "$a.status"); rb=$(cat "$b.status")
        verdict=same
        ext=mlir; [ "$cfg" != jar ] || ext=jar
        if [ "$kind" = compile-error ]; then
            if [ "$ra" = 0 ]; then verdict="js-compiled"
            elif [ "$ra" != "$rb" ]; then verdict="status js=$ra jvm=$rb"
            elif ! cmp -s <(report_text "$a.log") <(report_text "$b.log"); then verdict="report-differs"
            fi
        else
            if [ "$ra" != 0 ] || [ ! -s "$a.$ext" ]; then verdict="js-failed($ra)"
            elif [ "$rb" != 0 ] || [ ! -s "$b.$ext" ]; then verdict="jvm-failed($rb)"
            elif ! cmp -s "$a.$ext" "$b.$ext"; then verdict="$ext-differs"
            fi
        fi
        printf '%s\t%s\t%s\t%s\n' "$tag" "$s" "$t" "$verdict" >> "$summary"
        if [ "$verdict" = same ]; then pass=$((pass + 1)); else fail=$((fail + 1)); echo "FAIL $tag $s $t: $verdict"; fi
    done
done
echo "jvm-bootstrap-smoke: $pass same, $fail different (configs: $CONFIGS; details in $summary)"
[ "$fail" = 0 ]
