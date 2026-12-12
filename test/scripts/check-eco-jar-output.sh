#!/bin/sh
# check-eco-jar-output.sh — `eco make --output=x.jar` with a native `eco` (T-DRIVER host 2,
# plans/jvm-phase2-08-driver.md): the lowering runs in process (eco_jvm_lower_to_jar from
# EcoJvmDriverStatic), finding eco-runtime.jar through the runtime-file resolver.
#
#   usage: check-eco-jar-output.sh <repo-root> <build-dir> <eco binary>
#
# Builds test/elm/src/AddTest.elm in a throwaway project (test/elm's elm.json, a link to its src/)
# with the native eco and with the JavaScript-hosted compiler (compiler/bin/index.js, which runs
# eco-jvmc), and checks that:
#   1. the native build succeeds and `java -jar` prints `AddTest: 42` with no JVM warning;
#   2. both hosts give the same jar, byte for byte;
#   3. a missing runtime jar is a JVM LOWERING ERROR naming ECO_JVM_RUNTIME_JAR.
# ECO_* variables other than ECO_HOME are cleared. Exit 0 = all passed.
set -u

ROOT="$1"
BUILD="$2"
ECO="$3"
JAVA="${ECO_JAVA:-$BUILD/toolchain/jdk/bin/java}"

for f in "$ECO" "$JAVA" "$BUILD/runtime/src/codegen/jvm/eco-jvmc" "$BUILD/jvm/eco-runtime.jar"; do
    if [ ! -e "$f" ]; then
        echo "check-eco-jar-output: missing $f" >&2
        exit 2
    fi
done

for v in $(env | sed -n 's/^\(ECO_[A-Za-z0-9_]*\)=.*/\1/p'); do
    [ "$v" = ECO_HOME ] || unset "$v"
done

T=$(mktemp -d "${TMPDIR:-/tmp}/eco-jar-native-XXXXXX")
fail=0
check() {
    if [ "$1" -eq 0 ]; then echo "PASS $2"; else echo "FAIL $2"; fail=1; fi
}
project() {
    mkdir -p "$T/$1"
    cp "$ROOT/test/elm/elm.json" "$T/$1/elm.json"
    ln -s "$ROOT/test/elm/src" "$T/$1/src"
}

project native
(cd "$T/native" && "$ECO" make src/AddTest.elm --output=app.jar) > "$T/native.log" 2>&1
check $? "native eco make --output=app.jar"
grep -q 'AddTest ───> app.jar' "$T/native.log"
check $? "native report names the jar"
"$JAVA" -jar "$T/native/app.jar" > "$T/run.out" 2> "$T/run.err"
rc=$?
grep -q 'AddTest: 42' "$T/run.out" "$T/run.err" && [ "$rc" -eq 0 ] && ! grep -q WARNING "$T/run.err"
check $? "java -jar runs the native eco's jar"

project js
(cd "$T/js" && GUIDA_JS_PATH="$BUILD/compiler/build-xhr/bin/guida.js" \
    node "$ROOT/compiler/bin/index.js" make src/AddTest.elm --output=app.jar) > "$T/js.log" 2>&1
check $? "JavaScript-hosted eco make --output=app.jar"
cmp -s "$T/native/app.jar" "$T/js/app.jar"
check $? "native and JavaScript hosts give the same jar"

project noruntime
(cd "$T/noruntime" && ECO_JVM_RUNTIME_JAR=/nonexistent/eco-runtime.jar "$ECO" make src/AddTest.elm --output=app.jar) \
    > "$T/noruntime.log" 2>&1
rc=$?
[ "$rc" -ne 0 ] && grep -q 'JVM LOWERING ERROR' "$T/noruntime.log" \
    && grep -q 'eco-runtime.jar not found at /nonexistent/eco-runtime.jar (set ECO_JVM_RUNTIME_JAR)' "$T/noruntime.log"
check $? "a missing runtime jar is a JVM lowering error"

if [ "$fail" -ne 0 ]; then
    echo "check-eco-jar-output: FAILED (logs in $T)" >&2
    exit 1
fi
rm -rf "$T"
echo "check-eco-jar-output: OK"
