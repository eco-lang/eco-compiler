#!/usr/bin/env bash
# Checks the write-before-publication rule of a list cell's tail (JVM phase 6 K5,
# plans/jvm-phase6-03-forward-lists.md; invariant JVM_REP_010; design_docs/jvm-backend/values-and-shapes.md §2.2).
# eco.runtime.Cons.tail is not final so that the runtime's list builders can make a result first to last:
# each new cell is made with an empty tail and linked from its predecessor before the list is returned.
# A cell's tail is written only by the runtime builder that allocated it, only before that builder returns
# the list, and never after the cell is reachable from Elm code. This script keeps the writers to the
# places that follow the rule:
#
#  - a `putfield` of the tail (eco/runtime/Cons.tail, or `tail` through any eco/runtime/shape class) only
#    in eco.runtime.Cons itself, in its constructor and in Cons.linkTail (the one write path);
#  - a call of Cons.linkTail (package-private, so javac already keeps it inside eco.runtime) only in the
#    builders: eco.runtime.ListOps, eco.runtime.ListBuilder and eco.runtime.Rt.
#
# How: compiles runtime/jvm/src + <lib>-kernel/jvm/src, then test/jvm/selftest and test/jvm/hosts
# against them, disassembles every class (javap -c -p) and fails on any such instruction elsewhere.
# Extra arguments are program jars or class directories (for example a bench.jar or a corpus jar)
# that are scanned too: generated code must never write a tail or call linkTail at all.
#
# Usage: test/scripts/check-jvm-cons-tail-writes.sh [jar-or-class-dir ...]
#   JDK   default build/toolchain/jdk (javac and javap from its bin/)
# Prints each offending instruction as "<class>.<method>: <instruction>" and exits 1 if there is any;
# exits 2 when the sources do not compile or the JDK is missing; exits 0 when clean.
# A bash script: under another sh it re-executes itself with bash.
if [ -z "${BASH_VERSION:-}" ]; then exec bash "$0" "$@"; fi
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
JDK="${JDK:-$ROOT/build/toolchain/jdk}"
JAVAC="$JDK/bin/javac"
JAVAP="$JDK/bin/javap"
JAR="$JDK/bin/jar"
[[ -x "$JAVAC" && -x "$JAVAP" ]] || { echo "check-jvm-cons-tail-writes: no JDK at $JDK (build target jvm-jdk)" >&2; exit 2; }

tmp="$(mktemp -d "${TMPDIR:-/tmp}/jvm-cons-tail.XXXXXX")"
trap 'rm -rf -- "$tmp"' EXIT
mkdir -p "$tmp/classes" "$tmp/test-classes" "$tmp/extra"

# 1. Compile the runtime, the kernels and the self-tests.
# Vendored third-party Java (<lib>-kernel/vendor/<name>/src, eco_jvm_add_vendor_sources in cmake/EcoJvm.cmake)
# compiles first, into its own directory used only as class path, so the scan below sees eco's classes alone.
mkdir -p "$tmp/vendor-classes"
find "$ROOT"/*-kernel/vendor/*/src -name '*.java' 2>/dev/null | LC_ALL=C sort > "$tmp/vendor.txt"
if [[ -s "$tmp/vendor.txt" ]] &&
   ! "$JAVAC" --release 27 -encoding UTF-8 -nowarn -d "$tmp/vendor-classes" "@$tmp/vendor.txt" > "$tmp/javac-vendor.txt" 2>&1; then
    cat "$tmp/javac-vendor.txt" >&2
    echo "check-jvm-cons-tail-writes: the vendored Java sources do not compile (see above)" >&2
    exit 2
fi
find "$ROOT/runtime/jvm/src" "$ROOT"/*-kernel/jvm/src -name '*.java' | LC_ALL=C sort > "$tmp/src.txt"
find "$ROOT/test/jvm/selftest" "$ROOT/test/jvm/hosts" -name '*.java' | LC_ALL=C sort > "$tmp/test.txt"
if ! "$JAVAC" --release 27 -encoding UTF-8 -nowarn -cp "$tmp/vendor-classes" -d "$tmp/classes" "@$tmp/src.txt" > "$tmp/javac.txt" 2>&1 ||
   ! { [[ ! -s "$tmp/test.txt" ]] ||
       "$JAVAC" --release 27 -encoding UTF-8 -nowarn -cp "$tmp/classes:$tmp/vendor-classes" -d "$tmp/test-classes" "@$tmp/test.txt" \
           >> "$tmp/javac.txt" 2>&1; }; then
    cat "$tmp/javac.txt" >&2
    echo "check-jvm-cons-tail-writes: the JVM sources do not compile (see above; Cons.linkTail used outside" \
         "eco.runtime is reported as 'not public')" >&2
    exit 2
fi
find "$tmp/classes" "$tmp/test-classes" -name '*.class' | LC_ALL=C sort > "$tmp/classes.txt"

# 2. Extra program jars / class directories: every class in them is scanned with no class allowed.
k=0
for x in "$@"; do
    k=$((k + 1))
    if [[ -d "$x" ]]; then
        find "$x" -name '*.class' | LC_ALL=C sort >> "$tmp/extra.txt"
    elif [[ -f "$x" ]]; then
        mkdir -p "$tmp/extra/$k"
        (cd "$tmp/extra/$k" && "$JAR" xf "$x")
        find "$tmp/extra/$k" -name '*.class' | LC_ALL=C sort >> "$tmp/extra.txt"
    else
        echo "check-jvm-cons-tail-writes: no such jar or directory: $x" >&2
        exit 2
    fi
done
touch "$tmp/extra.txt"
nsrc=$(wc -l < "$tmp/classes.txt")
nextra=$(wc -l < "$tmp/extra.txt")

# 3. Scan. `scope` is "src" for the runtime/kernel/test classes (the allow-list applies) and "extra" for
# the extra classes (nothing allowed). javap prints a field or method of the class itself without its
# owner ("Field tail:Ljava/lang/Object;"), so a bare name counts as the current class's.
scan() {
    local list=$1 scope=$2
    [[ -s "$list" ]] || return 0
    xargs -d '\n' "$JAVAP" -c -p < "$list" 2>&1 | awk -v scope="$scope" '
    /^Compiled from / { next }
    /^(public |protected |private |final |abstract |sealed |non-sealed |static )*(class|interface|enum|record) / {
        cls = $0
        sub(/^.*(class|interface|enum|record) /, "", cls)
        sub(/[ <{].*$/, "", cls)
        gsub(/\./, "/", cls)
        method = ""
        next
    }
    /^  [^ ].*\(.*\)/ { method = $0; sub(/^ +/, "", method); next }
    /putfield/ || /invoke(virtual|special|static|interface)/ {
        ref = $0
        if (ref !~ /\/\/ (Field|Method|InterfaceMethod) /) next
        sub(/^.*\/\/ (Field|Method|InterfaceMethod) /, "", ref)
        owner = cls
        name = ref
        if (ref ~ /^[A-Za-z0-9_$\/]+\./) {
            owner = ref; sub(/\.[^.]*$/, "", owner)
            name = ref; sub(/^[A-Za-z0-9_$\/]+\./, "", name)
        }
        sub(/:.*$/, "", name)
        cellOwner = (owner == "eco/runtime/Cons" || owner ~ /^eco\/runtime\/shape\//)
        if (!cellOwner) next
        if ($0 ~ /putfield/ && name == "tail") {
            ok = (scope == "src" && cls == "eco/runtime/Cons" &&
                  (method ~ /eco\.runtime\.Cons\(/ || method ~ / linkTail\(/))
        } else if ($0 ~ /invoke/ && name == "linkTail") {
            ok = (scope == "src" && cls ~ /^eco\/runtime\/(ListOps|ListBuilder|Rt)$/)
        } else {
            next
        }
        if (!ok) {
            ins = $0; sub(/^ +[0-9]+: /, "", ins); gsub(/ +/, " ", ins)
            print cls "." method ": " ins
            bad++
        }
    }
    END { exit bad > 0 ? 1 : 0 }'
}

rc=0
scan "$tmp/classes.txt" src > "$tmp/offenders.txt" || rc=1
scan "$tmp/extra.txt" extra >> "$tmp/offenders.txt" || rc=1
if [[ $rc -ne 0 ]]; then
    sort -u "$tmp/offenders.txt"
    echo "check-jvm-cons-tail-writes: $(sort -u "$tmp/offenders.txt" | wc -l) write(s) of a list cell's tail" \
         "outside Cons.linkTail's builders (ListOps, ListBuilder, Rt); see JVM_REP_010" >&2
    exit 1
fi
echo "check-jvm-cons-tail-writes: OK ($nsrc classes${nextra:+, $nextra extra})"
