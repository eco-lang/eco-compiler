#!/usr/bin/env bash
# Checks the chunk-view rules of JVM lists (JVM phase 6 K7, plans/jvm-phase6-04-chunked-lists.md; invariants
# JVM_REP_004, JVM_SHAPE_001, JVM_SHAPE_004; design_docs/jvm-backend/values-and-shapes.md §2.2). A chunk view
# (eco.runtime.shape.ChunkJ/ChunkD/ChunkC/ChunkO) is a subclass of its kind's cell class (ConsJ ...), so
# code that tests a cell's exact class would misread a view, and views must come from one place:
#
#  - no class literal of a cell or view class (`ldc class eco/runtime/shape/Cons<x>` or `Chunk<x>`, the
#    bytecode of `X.class`, as in `v.getClass() == ConsJ.class`) in the runtime, the kernels or a program,
#    outside the shape classes themselves and eco.runtime.Shapes; `instanceof ConsJ` is fine (a view is
#    one), an exact-class test is not;
#  - a view is constructed (`invokespecial eco/runtime/shape/Chunk<x>."<init>"`) only in the shape
#    classes and eco.runtime.Shapes (Shapes.chunkJ/chunkD/chunkC/chunkO), never in the kernels, the
#    self-tests or a program;
#  - with --no-tail-getfield (for program jars once eco-jvmc reads tails with Cons.tail(), plan 04 S1):
#    no `getfield eco/runtime/Cons.tail` (or a tail field through a shape class) in the extra classes that
#    is not null-tested within the next three instructions. Generated code reads a tail with Cons.tail();
#    its one reader of the field itself is the list-cursor step of an scf.while walk (JVM_CGEN_012,
#    `getfield tail; astore n; aload n; ifnull`), which treats null as a view whose run continues.
#
# How: compiles runtime/jvm/src + <lib>-kernel/jvm/src, then test/jvm/selftest and test/jvm/hosts
# against them, disassembles every class (javap -c -p) and fails on any such instruction where it is
# not allowed. Self-tests may name cell classes (they check classes on purpose) but not construct
# views. Extra arguments are program jars or class directories, scanned with nothing allowed.
#
# Usage: test/scripts/check-jvm-chunk-views.sh [--no-tail-getfield] [jar-or-class-dir ...]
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
[[ -x "$JAVAC" && -x "$JAVAP" ]] || { echo "check-jvm-chunk-views: no JDK at $JDK (build target jvm-jdk)" >&2; exit 2; }

notail=0
if [[ "${1:-}" == "--no-tail-getfield" ]]; then
    notail=1
    shift
fi

tmp="$(mktemp -d "${TMPDIR:-/tmp}/jvm-chunk-views.XXXXXX")"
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
    echo "check-jvm-chunk-views: the vendored Java sources do not compile (see above)" >&2
    exit 2
fi
find "$ROOT/runtime/jvm/src" "$ROOT"/*-kernel/jvm/src -name '*.java' | LC_ALL=C sort > "$tmp/src.txt"
find "$ROOT/test/jvm/selftest" "$ROOT/test/jvm/hosts" -name '*.java' | LC_ALL=C sort > "$tmp/test.txt"
if ! "$JAVAC" --release 27 -encoding UTF-8 -nowarn -cp "$tmp/vendor-classes" -d "$tmp/classes" "@$tmp/src.txt" > "$tmp/javac.txt" 2>&1 ||
   ! { [[ ! -s "$tmp/test.txt" ]] ||
       "$JAVAC" --release 27 -encoding UTF-8 -nowarn -cp "$tmp/classes:$tmp/vendor-classes" -d "$tmp/test-classes" "@$tmp/test.txt" \
           >> "$tmp/javac.txt" 2>&1; }; then
    cat "$tmp/javac.txt" >&2
    echo "check-jvm-chunk-views: the JVM sources do not compile (see above)" >&2
    exit 2
fi
find "$tmp/classes" -name '*.class' | LC_ALL=C sort > "$tmp/classes.txt"
find "$tmp/test-classes" -name '*.class' | LC_ALL=C sort > "$tmp/tests.txt"

# 2. Extra program jars / class directories: every class in them is scanned with nothing allowed.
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
        echo "check-jvm-chunk-views: no such jar or directory: $x" >&2
        exit 2
    fi
done
touch "$tmp/extra.txt"
nsrc=$(( $(wc -l < "$tmp/classes.txt") + $(wc -l < "$tmp/tests.txt") ))
nextra=$(wc -l < "$tmp/extra.txt")

# 3. Scan. `scope`: "src" (runtime and kernels), "test" (self-tests: may name cell classes) or "extra"
# (program classes: nothing allowed). javap prints a member of the class itself without its owner.
scan() {
    local list=$1 scope=$2
    [[ -s "$list" ]] || return 0
    xargs -d '\n' "$JAVAP" -c -p < "$list" 2>&1 | awk -v scope="$scope" -v notail="$notail" '
    /^Compiled from / { next }
    /^(public |protected |private |final |abstract |sealed |non-sealed |static )*(class|interface|enum|record) / {
        flush()
        cls = $0
        sub(/^.*(class|interface|enum|record) /, "", cls)
        sub(/[ <{].*$/, "", cls)
        gsub(/\./, "/", cls)
        method = ""
        shapeCls = (cls ~ /^eco\/runtime\/shape\/[A-Za-z0-9]+$/ || cls == "eco/runtime/Shapes")
        next
    }
    /^  [^ ].*\(.*\)/ { flush(); method = $0; sub(/^ +/, "", method); next }
    pend > 0 && /^ +[0-9]+: / {
        if ($0 ~ /ifnull|ifnonnull/) { pend = 0 } else if (--pend == 0) { reportLine(pendLine) }
    }
    /\/\/ class / && /ldc/ {
        ref = $0; sub(/^.*\/\/ class /, "", ref); sub(/[ ;].*$/, "", ref)
        if (ref ~ /^eco\/runtime\/shape\/(Cons|Chunk)[OJDC]$/ && !shapeCls && scope != "test") {
            report()
        }
        next
    }
    /invokespecial/ && /\/\/ Method / {
        ref = $0; sub(/^.*\/\/ Method /, "", ref)
        if (ref ~ /^eco\/runtime\/shape\/Chunk[OJDC]\."<init>"/ && !shapeCls) {
            report()
        }
        next
    }
    notail == 1 && scope == "extra" && /getfield/ && /\/\/ Field / {
        ref = $0; sub(/^.*\/\/ Field /, "", ref)
        if (ref ~ /^eco\/runtime\/(Cons|shape\/[A-Za-z0-9]+)\.tail:/) {
            flush()
            pend = 4; pendLine = $0 # this instruction, then three more for the null test
            pend--
        }
        next
    }
    function report() { reportLine($0) }
    function reportLine(line,   ins) {
        ins = line; sub(/^ +[0-9]+: /, "", ins); gsub(/ +/, " ", ins)
        print cls "." method ": " ins
        bad++
    }
    function flush() { if (pend > 0) { reportLine(pendLine) } pend = 0 }
    END { flush(); exit bad > 0 ? 1 : 0 }'
}

rc=0
scan "$tmp/classes.txt" src > "$tmp/offenders.txt" || rc=1
scan "$tmp/tests.txt" test >> "$tmp/offenders.txt" || rc=1
scan "$tmp/extra.txt" extra >> "$tmp/offenders.txt" || rc=1
if [[ $rc -ne 0 ]]; then
    sort -u "$tmp/offenders.txt"
    echo "check-jvm-chunk-views: $(sort -u "$tmp/offenders.txt" | wc -l) exact-class test(s) of a list cell," \
         "view construction(s) outside Shapes, or tail getfield(s); see JVM_REP_004, JVM_SHAPE_001" >&2
    exit 1
fi
echo "check-jvm-chunk-views: OK ($nsrc classes${nextra:+, $nextra extra})"
