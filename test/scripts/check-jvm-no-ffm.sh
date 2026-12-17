#!/usr/bin/env bash
# Checks that no Java code of the JVM backend makes a native call (plans/jvm-pure-java-kernels.md P1; E7 in
# plans/jvm-phase2-00-master.md; JVM_IO_003): a program jar runs on any JVM with no
# --enable-native-access grant and no restricted-method warning (JVM_IO_004).
#
# Two layers:
#  1. The compiled classes. The script compiles every Java source as its build does
#     (runtime/jvm/src + <lib>-kernel/jvm/src; test/jvm/selftest and test/jvm/hosts against them;
#     runtime/jvm/tools and <lib>-kernel/jvm/tools; test/jvm/tools/boxcensus),
#     reads each class's constant pool and flags (javap -v -p) and fails on:
#       - any reference to a class in java/lang/foreign/ (the FFM API);
#       - a reference to Module.isNativeAccessEnabled, Linker, SymbolLookup, System.load/loadLibrary or
#         Runtime.load/loadLibrary (restricted or JNI entry points);
#       - a method with the ACC_NATIVE flag (JNI).
#     Working on bytecode sees real references only, including those inside lambdas, never comments.
#  2. The sources: @SuppressWarnings("restricted") anywhere under runtime/jvm, <lib>-kernel/jvm or
#     test/jvm (it would hide javac's warning for a restricted call
#     javac can see) and an import of java.lang.foreign.
#
# Usage: test/scripts/check-jvm-no-ffm.sh
#   JDK   default build/toolchain/jdk (javac and javap from its bin/)
# Prints each offence as "<class or file>: <what>" and exits 1 if there is any; exits 2 when the
# sources do not compile or the JDK is missing; exits 0 when clean.
# A bash script: under another sh it re-executes itself with bash.
if [ -z "${BASH_VERSION:-}" ]; then exec bash "$0" "$@"; fi
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
JDK="${JDK:-$ROOT/build/toolchain/jdk}"
JAVAC="$JDK/bin/javac"
JAVAP="$JDK/bin/javap"
[[ -x "$JAVAC" && -x "$JAVAP" ]] || { echo "check-jvm-no-ffm: no JDK at $JDK (build target jvm-jdk)" >&2; exit 2; }

tmp="$(mktemp -d "${TMPDIR:-/tmp}/jvm-no-ffm.XXXXXX")"
trap 'rm -rf -- "$tmp"' EXIT
mkdir -p "$tmp/classes" "$tmp/test-classes" "$tmp/tools-classes" "$tmp/census-classes"

# 1. Compile.
jc() {   # <out dir> <source list> [javac options...]
    local out="$1" list="$2"; shift 2
    [[ -s "$list" ]] || return 0
    "$JAVAC" --release 27 -encoding UTF-8 -nowarn "$@" -d "$out" "@$list" >> "$tmp/javac.txt" 2>&1
}
# Vendored third-party Java (<lib>-kernel/vendor/<name>/src, eco_jvm_add_vendor_sources in cmake/EcoJvm.cmake)
# compiles first, into its own directory used only as class path, so the scan below sees eco's classes alone.
mkdir -p "$tmp/vendor-classes"
find "$ROOT"/*-kernel/vendor/*/src -name '*.java' 2>/dev/null | LC_ALL=C sort > "$tmp/vendor.txt"
if [[ -s "$tmp/vendor.txt" ]] &&
   ! "$JAVAC" --release 27 -encoding UTF-8 -nowarn -d "$tmp/vendor-classes" "@$tmp/vendor.txt" > "$tmp/javac-vendor.txt" 2>&1; then
    cat "$tmp/javac-vendor.txt" >&2
    echo "check-jvm-no-ffm: the vendored Java sources do not compile (see above)" >&2
    exit 2
fi
find "$ROOT/runtime/jvm/src" "$ROOT"/*-kernel/jvm/src -name '*.java' | LC_ALL=C sort > "$tmp/src.txt"
find "$ROOT/test/jvm/selftest" "$ROOT/test/jvm/hosts" -name '*.java' | LC_ALL=C sort > "$tmp/test.txt"
find "$ROOT/runtime/jvm/tools" "$ROOT"/*-kernel/jvm/tools -name '*.java' 2>/dev/null | LC_ALL=C sort > "$tmp/tools.txt"
find "$ROOT/test/jvm/tools/boxcensus/src" -name '*.java' 2>/dev/null | LC_ALL=C sort > "$tmp/census.txt"
if ! jc "$tmp/classes" "$tmp/src.txt" -cp "$tmp/vendor-classes" ||
   ! jc "$tmp/test-classes" "$tmp/test.txt" -cp "$tmp/classes:$tmp/vendor-classes" ||
   ! jc "$tmp/tools-classes" "$tmp/tools.txt" ||
   ! jc "$tmp/census-classes" "$tmp/census.txt"; then
    cat "$tmp/javac.txt" >&2
    echo "check-jvm-no-ffm: the JVM sources do not compile (see above)" >&2
    exit 2
fi

# 2. Constant pools and method flags.
find "$tmp/classes" "$tmp/test-classes" "$tmp/tools-classes" "$tmp/census-classes" -name '*.class' |
    LC_ALL=C sort > "$tmp/classes.txt"
xargs -d '\n' "$JAVAP" -v -p < "$tmp/classes.txt" > "$tmp/javap.txt" 2>&1
: > "$tmp/offenders.txt"
awk '
/^Classfile / {
    cls = $2
    sub(/^.*\/(test-|tools-|census-)?classes\//, "", cls)
    sub(/\.class$/, "", cls)
    next
}
/= (Class|Fieldref|Methodref|InterfaceMethodref)[ \t]/ {
    ref = $0
    sub(/^.*\/\/ */, "", ref)
    if (ref ~ /java\/lang\/foreign\// ||
        ref ~ /^java\/lang\/Module\.isNativeAccessEnabled:/ ||
        ref ~ /^java\/lang\/(System|Runtime)\.(load|loadLibrary):/) {
        print cls ": " ref
    }
    next
}
/^ *flags: .*ACC_NATIVE/ { print cls ": native method" }
' "$tmp/javap.txt" >> "$tmp/offenders.txt"

# 3. Sources.
grep -rn --include='*.java' -E '@SuppressWarnings\([^)]*"restricted"|^import (static )?java\.lang\.foreign\.' \
    "$ROOT/runtime/jvm" "$ROOT"/*-kernel/jvm "$ROOT/test/jvm" | sed "s#^$ROOT/##" >> "$tmp/offenders.txt" || true

if [[ -s "$tmp/offenders.txt" ]]; then
    sort -u "$tmp/offenders.txt"
    echo "check-jvm-no-ffm: $(sort -u "$tmp/offenders.txt" | wc -l) native-call reference(s) in the Java sources;" \
         "the kernels use plain Java and the JDK only (JVM_IO_003)" >&2
    exit 1
fi
echo "check-jvm-no-ffm: OK ($(wc -l < "$tmp/classes.txt") classes)"
