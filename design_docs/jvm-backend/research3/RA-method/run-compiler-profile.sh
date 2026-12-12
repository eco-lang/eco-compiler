#!/usr/bin/env bash
# RA-shapes section 5(i): the JVM-hosted compiler compiling eco-system/HashTypedTest (the largest
# E2E program), once plainly (timed) and once under JfrWrap (allocation by class and by site).
# Launch as test/scripts/jvm-bootstrap-smoke.sh does (env -i, private ECO_HOME seeded from
# ~/.eco/0.2.0, -Xmx3g -Xss16m --enable-native-access=ALL-UNNAMED -XX:-DontCompileHugeMethods).
set -euo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
B="${BUILD:-/work/build}"
R="${1:-/tmp/jvm3/ra/compile}"
JAVA="$B/toolchain/jdk/bin/java"
CP="$B/compiler/build-jvm/bin/eco-compiler.jar"
mkdir -p "$R/eco-system" "$R/tools"
[ -d "$R/eco-home/0.2.0" ] || { mkdir -p "$R/eco-home"; cp -a "$HOME/.eco/0.2.0" "$R/eco-home/0.2.0"; }
touch "$R/eco-home/0.2.0/packages/registry.dat"
cp -p /work/test/eco-system/elm.json "$R/eco-system/"
ln -sfn /work/test/eco-system/src "$R/eco-system/src"
"$B/toolchain/jdk/bin/javac" -cp "$B/jvm/eco-runtime.jar" -d "$R/tools" "$HERE/JfrWrap.java"
run() { # $1 tag, rest: java main + args prefix
    local tag="$1"; shift
    ( cd "$R/eco-system" && ulimit -c 0 && env -i HOME="$HOME" PATH="$PATH" ECO_HOME="$R/eco-home" \
        GUIDA_JS_PATH="$B/compiler/build-xhr/bin/guida.js" ECO_JVMC="$B/runtime/src/codegen/jvm/eco-jvmc" \
        ECO_JVM_RUNTIME_JAR="$B/jvm/eco-runtime.jar" \
        /usr/bin/time -v -o "$R/time-$tag.txt" "$JAVA" -Xmx3g -Xss16m --enable-native-access=ALL-UNNAMED \
        -XX:-DontCompileHugeMethods "$@" make src/HashTypedTest.elm --output="$R/HashTypedTest-$tag.mlir" \
        --builddir="ra_$tag" --local-package eco/system=/work/system-kernel-cpp \
        --local-package eco/experimental=/work/experimental-kernel-cpp ) > "$R/$tag.log" 2>&1
}
run plain -Xlog:gc*:file="$R/gc-plain.log" -cp "$CP" eco.program.Main
run jfr -Djfrwrap.out="$R/hashtyped.jfr" -cp "$R/tools:$CP" JfrWrap
"$B/toolchain/jdk/bin/jfr" print --json --stack-depth 6 --events jdk.ObjectAllocationSample "$R/hashtyped.jfr" > "$R/alloc.json"
python3 -I "$HERE/jfr_alloc.py" "$R/alloc.json" > "$R/alloc.txt"
grep -E 'Elapsed|User time|Maximum resident' "$R/time-plain.txt"
