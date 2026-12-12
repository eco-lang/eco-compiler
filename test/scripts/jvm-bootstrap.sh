#!/usr/bin/env bash
# The compiler self-build on the JVM (plans/jvm-phase2-09-bootstrap.md; master plan T-BOOT):
#
#   stage1  J1a  the JS-hosted compiler (Stage 1 guida.js) compiles the compiler under the JVM
#                profile                                                  -> M1  bin/eco-compiler-jvm.mlir
#   jar1    J1b  eco-jvmc M1                                               -> jar1 bin/eco-compiler.jar
#   smoke        jvm-bootstrap-smoke.sh with jar1 against the JS-hosted compiler
#   stage2  J2   jar1 on the JVM compiles the compiler with the same inputs -> M2 bin/eco-compiler-jvm-2.mlir,
#                then eco-jvmc M2                                          -> jar2 bin/eco-compiler-2.jar
#   stage2jar J2j  jar1 on the JVM runs `make --output=bin/eco-compiler-3.jar` on the compiler: the
#                jar output kind (embedded JVM profile; the compiler's NativeDriver runs eco-jvmc,
#                which bundles the runtime)                                -> jar3 bin/eco-compiler-3.jar
#   verify       require M1 == M2 and jar1 == jar2 (and == jar3 when stage2jar ran), byte for byte
#                                                                          -> bin/jvm-bootstrap.stamp
#   all          stage1 jar1 stage2 stage2jar verify (the smoke gate is separate)
#
# Everything lives under $OUT (default build/compiler/build-jvm). Each stage compiles cold in its
# own project directory (stage1/, stage2/: the elm.json of build-kernel and links to compiler/src,
# the generated version module and eco-kernel-cpp/src; their eco-stuff is deleted first) with its
# own ECO_HOME (eco-home-1/, -2/, -3/), seeded afresh from ECO_SEED without any package's
# compiled artifacts, so each host builds every cache it reads with its own kernels. The
# environment is cleared (env -i) except HOME, PATH and ECO_HOME. Wall time and peak memory of
# each compile go to bin/timing-j1.txt, timing-j2.txt and timing-j2jar.txt (GNU time -v).
#
# Usage: test/scripts/jvm-bootstrap.sh <step>...
# Environment (defaults for the `build` tree):
#   BUILD          build/        OUT        $BUILD/compiler/build-jvm
#   GUIDA_JS_PATH  $BUILD/compiler/build-xhr/bin/guida.js
#   ECO_JVMC       $BUILD/runtime/src/codegen/jvm/eco-jvmc
#   RUNTIME_JAR    $BUILD/jvm/eco-runtime.jar (on the classpath unless eco-jvmc bundles it)
#   JAVA           $BUILD/toolchain/jdk/bin/java
#   JVM_HEAP       14g (stage 2's -Xmx)     JVM_EXTRA  more java options for stage 2
#   ECO_SEED       package cache to seed from (default ~/.eco/0.2.0)
#   VERSION_DIR    the generated version module dir (default $BUILD/compiler/version)
#   ECO_JVM_CP_EXTRA  classes put BEFORE the compiler jar on stage 2's classpath (stand-ins)
#   HEAVY_LOCK     a lock file: when set, each self-compile runs under `flock HEAVY_LOCK nice -n 5`,
#                  so heavy jobs on a shared machine run one at a time
if [ -z "${BASH_VERSION:-}" ]; then exec bash "$0" "$@"; fi
set -euo pipefail

REPO="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
BUILD="${BUILD:-$REPO/build}"
OUT="${OUT:-$BUILD/compiler/build-jvm}"
GUIDA_JS_PATH="${GUIDA_JS_PATH:-$BUILD/compiler/build-xhr/bin/guida.js}"
ECO_JVMC="${ECO_JVMC:-$BUILD/runtime/src/codegen/jvm/eco-jvmc}"
RUNTIME_JAR="${RUNTIME_JAR:-$BUILD/jvm/eco-runtime.jar}"
JAVA="${JAVA:-$BUILD/toolchain/jdk/bin/java}"
JVM_HEAP="${JVM_HEAP:-14g}"
JVM_EXTRA="${JVM_EXTRA:-}"
ECO_SEED="${ECO_SEED:-$HOME/.eco/0.2.0}"
VERSION_DIR="${VERSION_DIR:-$BUILD/compiler/version}"
ECO_JVM_CP_EXTRA="${ECO_JVM_CP_EXTRA:-}"
PROFILE="$REPO/test/jvm/eco-jvm-profile.json"
BIN="$OUT/bin"
M1="$BIN/eco-compiler-jvm.mlir"; JAR1="$BIN/eco-compiler.jar"
M2="$BIN/eco-compiler-jvm-2.mlir"; JAR2="$BIN/eco-compiler-2.jar"; JAR3="$BIN/eco-compiler-3.jar"
TIME=/usr/bin/time
HEAVY=()
[ -z "${HEAVY_LOCK:-}" ] || HEAVY=(flock "$HEAVY_LOCK" nice -n 5)
# Hermetic: registry.dat is touched just before each compile starts, so the compiler's registry
# refresh (Builder/Deps/Registry.elm `update`, Normal policy: only when older than 30 minutes)
# never contacts the package server. The seed must hold every package the compiler needs.
FRESH_REG=(bash -c 'touch -- "$1" && shift && exec "$@"' fresh-registry)

die() { echo "jvm-bootstrap: $*" >&2; exit 1; }

# The compile line of the compiler (compiler/CMakeLists.txt Stage 5/7a), under the JVM profile
# (given explicitly for MLIR output; a jar build applies the embedded profile itself).
compile_args() {
    local config=("--config=$PROFILE")
    case "$1" in *.jar) config=() ;; esac
    echo make --optimize --kernel-package eco/compiler \
        --local-package "eco/kernel=$REPO/eco-kernel-cpp" \
        --local-package "eco/system=$REPO/system-kernel-cpp" \
        "${config[@]}" "--output=$1" src/Terminal/Main.elm
}

# fresh_project <dir> <eco-home>: a cold project directory and a freshly seeded ECO_HOME.
fresh_project() {
    local dir="$1" home="$2"
    [ -d "$ECO_SEED" ] || die "no package cache to seed from at $ECO_SEED"
    [ -d "$VERSION_DIR" ] || die "no generated version module at $VERSION_DIR (build target guida)"
    rm -rf "$dir" "$home"
    mkdir -p "$dir" "$home"
    cp "$REPO/compiler/cmake/bootstrap/build-kernel/elm.json" "$dir/elm.json"
    ln -s "$REPO/compiler/src" "$dir/src"
    ln -s "$VERSION_DIR" "$dir/version"
    ln -s "$REPO/eco-kernel-cpp/src" "$dir/src-kernel"
    cp -a "$ECO_SEED" "$home/0.2.0"
    find "$home/0.2.0/packages" \( -name artifacts.dat -o -name typed-artifacts.dat \) -delete
}

# lower <mlir> <jar>: eco-jvmc, bundling the runtime when this eco-jvmc can (E10).
lower() {
    [ -x "$ECO_JVMC" ] || die "no eco-jvmc at $ECO_JVMC"
    if "$ECO_JVMC" --help 2>&1 | grep -q -- '--bundle-runtime'; then
        "$ECO_JVMC" "$1" -o "$2" "--bundle-runtime=$RUNTIME_JAR"
    else
        "$ECO_JVMC" "$1" -o "$2"
    fi
}

# The classpath that runs jar1: the runtime classes unless the jar bundles them.
compiler_cp() {
    local cp="$1"
    if ! "$(dirname "$JAVA")/jar" tf "$1" 2>/dev/null | grep -q '^eco/runtime/EcoMain.class$'; then cp="$RUNTIME_JAR:$cp"; fi
    [ -z "$ECO_JVM_CP_EXTRA" ] || cp="$ECO_JVM_CP_EXTRA:$cp"
    echo "$cp"
}

java_cmd() {
    # shellcheck disable=SC2206
    local extra=($JVM_EXTRA)
    echo "$JAVA" "-Xmx$JVM_HEAP" -Xss16m --enable-native-access=ALL-UNNAMED -XX:-DontCompileHugeMethods \
        "${extra[@]}" -cp "$(compiler_cp "$JAR1")" eco.program.Main
}

stage1() {
    [ -f "$GUIDA_JS_PATH" ] || die "no JS compiler at $GUIDA_JS_PATH (build target guida)"
    mkdir -p "$BIN"
    fresh_project "$OUT/stage1" "$OUT/eco-home-1"
    rm -f "$M1"
    echo "jvm-bootstrap: J1a: the JS-hosted compiler compiles the compiler under the JVM profile -> $M1"
    # shellcheck disable=SC2046
    ( cd "$OUT/stage1" && ulimit -c 0 && env -i HOME="$HOME" PATH="$PATH" ECO_HOME="$OUT/eco-home-1" \
        GUIDA_JS_PATH="$GUIDA_JS_PATH" "${HEAVY[@]}" "${FRESH_REG[@]}" "$OUT/eco-home-1/0.2.0/packages/registry.dat" "$TIME" -v -o "$BIN/timing-j1.txt" \
        node --stack-size=65536 --max-old-space-size=16384 --expose-gc "$REPO/compiler/bin/index.js" \
        $(compile_args "$M1") ) > "$BIN/stage1.log" 2>&1 || { tail -30 "$BIN/stage1.log" >&2; die "J1a failed (log $BIN/stage1.log)"; }
    [ -s "$M1" ] || die "J1a wrote no $M1"
    report_time j1 "$BIN/timing-j1.txt"
}

jar1() {
    [ -s "$M1" ] || die "no $M1: run stage1 first"
    echo "jvm-bootstrap: J1b: eco-jvmc -> $JAR1"
    lower "$M1" "$JAR1"
}

smoke() {
    [ -s "$JAR1" ] || die "no $JAR1: run jar1 first"
    ECO_COMPILER_CP="$(compiler_cp "$JAR1")" GUIDA_JS_PATH="$GUIDA_JS_PATH" BUILD="$BUILD" \
        ECO_JVMC="$ECO_JVMC" ECO_JVM_RUNTIME_JAR="$RUNTIME_JAR" \
        OUT="$OUT/smoke" ECO_SEED="$ECO_SEED" JAVA="$JAVA" bash "$REPO/test/scripts/jvm-bootstrap-smoke.sh"
}

# jvm_self_compile <name> <n> <output>: jar1 on the JVM compiles the compiler to <output>, in project
# stage<n>/ with ECO_HOME eco-home-<n>/; log bin/<name>.log, timing bin/timing-<name>.txt.
jvm_self_compile() {
    local name="$1" n="$2" output="$3"
    [ -s "$JAR1" ] || die "no $JAR1: run jar1 first"
    mkdir -p "$BIN"
    fresh_project "$OUT/stage$n" "$OUT/eco-home-$n"
    rm -f "$output"
    echo "jvm-bootstrap: $name: jar1 on the JVM compiles the compiler -> $output"
    # shellcheck disable=SC2046
    ( cd "$OUT/stage$n" && ulimit -c 0 && env -i HOME="$HOME" PATH="$PATH" ECO_HOME="$OUT/eco-home-$n" \
        ECO_JVMC="$ECO_JVMC" ECO_JVM_RUNTIME_JAR="$RUNTIME_JAR" \
        "${HEAVY[@]}" "${FRESH_REG[@]}" "$OUT/eco-home-$n/0.2.0/packages/registry.dat" \
        "$TIME" -v -o "$BIN/timing-$name.txt" $(java_cmd) $(compile_args "$output") ) > "$BIN/$name.log" 2>&1 ||
        { tail -30 "$BIN/$name.log" >&2; die "$name failed (log $BIN/$name.log)"; }
    [ -s "$output" ] || die "$name wrote no $output"
    report_time "$name" "$BIN/timing-$name.txt"
}

stage2() {
    rm -f "$JAR2"
    jvm_self_compile j2 2 "$M2"
    echo "jvm-bootstrap: j2: eco-jvmc -> $JAR2"
    lower "$M2" "$JAR2"
}

stage2jar() {
    jvm_self_compile j2jar 3 "$JAR3"
}

verify() {
    rm -f "$BIN/jvm-bootstrap.stamp"
    cmp "$M1" "$M2" || die "fixed point FAILED: M1 != M2 ($M1, $M2)"
    cmp "$JAR1" "$JAR2" || die "fixed point FAILED: jar1 != jar2 ($JAR1, $JAR2)"
    echo "jvm-bootstrap: fixed point: M1 == M2 ($(wc -c < "$M1") bytes), jar1 == jar2 ($(wc -c < "$JAR1") bytes)"
    if [ -e "$JAR3" ]; then
        cmp "$JAR1" "$JAR3" || die "jar output FAILED: jar1 != jar3 ($JAR1, $JAR3)"
        echo "jvm-bootstrap: jar output: the JVM-hosted \`make --output=.jar\` == jar1"
    fi
    touch "$BIN/jvm-bootstrap.stamp"
}

report_time() {
    local wall rss
    wall=$(sed -n 's/.*Elapsed (wall clock) time (h:mm:ss or m:ss): //p' "$2")
    rss=$(sed -n 's/.*Maximum resident set size (kbytes): //p' "$2")
    echo "jvm-bootstrap: $1: wall $wall, peak RSS $((rss / 1024)) MiB"
}

[ $# -gt 0 ] || set -- all
for step in "$@"; do
    case "$step" in
        stage1|jar1|smoke|stage2|stage2jar|verify) "$step" ;;
        all) stage1; jar1; stage2; stage2jar; verify ;;
        *) die "unknown step $step (stage1 jar1 smoke stage2 stage2jar verify all)" ;;
    esac
done
