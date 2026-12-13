#!/usr/bin/env bash
# Checks that the JVM representation of a JsArray stays behind its helper (phase 4 G10,
# plans/jvm-phase4-06-jsarray.md, design_docs/jvm-backend/arrays.md). A JsArray is a raw Java array
# told apart by class (long[] Int, double[] Float, int[] Char, Object[] everything else, one shared
# empty Object[]); only eco.runtime.JsArrays (the helper: kind test, accessors, builders) and
# eco.kernel.elm.JsArray (the kernel) may test or cast a value to one of those array classes. Every
# other walker (printer, equality, hash, Json, ports, Dynamic) goes through JsArrays, so an Int array
# can never be misread as an Object[] (or an internal Object[] as a JsArray) and the representation can
# change in one place.
#
# How: compiles jvm/runtime/src + jvm/kernel/src, disassembles every class (javap -c -p) and fails on any
# `checkcast` or `instanceof` whose operand class is [J, [D, [I or [Ljava/lang/Object; outside the
# allowed classes, unless the method is on the allow-list below. The allow-list names methods whose
# casts are of genuinely internal arrays, never of an Elm value: work stacks and queues held in generic
# java.util collections (an ArrayDeque<Object[]>.peek() compiles to a checkcast), clones of internal
# argument arrays, and I/O bookkeeping. An entry covers a whole method, so a JsArray cast added to an
# allow-listed method later is not caught: keep those methods' Elm-value reads on JsArrays.
# Generated code is not scanned: it touches no JsArray (all array operations are kernel calls); the
# arrays it builds (Rt.record/Rt.custom field arrays, Closure.apply argument arrays, ListOps.mapN's
# list array, dbg operands) are fresh internal arrays.
#
# Usage: test/scripts/check-jvm-array-access.sh
#   JDK   default build/toolchain/jdk (javac and javap from its bin/)
# Prints each offending instruction as "<class>.<method>: <op> <array class>" and exits 1 if there is
# any; exits 2 when the sources do not compile or the JDK is missing; exits 0 when clean.
# A bash script: under another sh it re-executes itself with bash.
if [ -z "${BASH_VERSION:-}" ]; then exec bash "$0" "$@"; fi
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
JDK="${JDK:-$ROOT/build/toolchain/jdk}"
JAVAC="$JDK/bin/javac"
JAVAP="$JDK/bin/javap"
[[ -x "$JAVAC" && -x "$JAVAP" ]] || { echo "check-jvm-array-access: no JDK at $JDK (build target jvm-jdk)" >&2; exit 2; }

# Classes that own the representation.
OWNERS='^eco\.runtime\.JsArrays(\$.*)?$|^eco\.kernel\.elm\.JsArray$'

# <class>.<method> whose array casts are of internal arrays only, with the reason.
ALLOW=(
    "eco.kernel.eco.dynamic.Walker.arrayElements"     # ArrayDeque<Object[]>/<int[]> work stacks of tree-node arrays read through JsArrays.objects
    "eco.kernel.platform.PortJson.collectArrayTree"   # the same stacks for the port encoder
    "eco.kernel.elm.json.JsonValue.equal"             # ArrayDeque<Object[]> of (x, y) pairs
    "eco.kernel.elm.json.PortBridge.encode"           # stack frames {keys, values} of Json forms (JsonValue.elements)
    "eco.kernel.elm.json.JsonBuild.objectOf"          # int[] member orderings
    "eco.runtime.ListOps.mapN"                        # clone of generated code's lists argument array
    "eco.kernel.platform.Effects.enqueueEffects"      # ArrayDeque<Object[]> effect queue entries {cmds, subs}
    "eco.kernel.io.http.H2Session.sendRegular"        # long[]/int[] flow-control counters in maps
    "eco.kernel.io.net.Conn.serviceReads"             # int[] read state
    "eco.kernel.io.stream.FdChannel.finish"           # long[] byte counters
    "eco.kernel.io.stream.FdChannel.readerMain"       # long[] byte counters
    "eco.kernel.io.stream.Streams.stdioIds"           # long[] stream ids
    "eco.kernel.io.ws.WsCore.closeFrameWritten"       # long[] frame state
    "eco.kernel.io.ws.WsCore.ended"                   # long[] frame state
    "eco.kernel.io.ws.WsCore.nextMask"                # int[] masking key
)

tmp="$(mktemp -d "${TMPDIR:-/tmp}/jvm-array-access.XXXXXX")"
trap 'rm -rf -- "$tmp"' EXIT
mkdir -p "$tmp/classes"

find "$ROOT/jvm/runtime/src" "$ROOT/jvm/kernel/src" -name '*.java' | LC_ALL=C sort > "$tmp/src.txt"
if ! "$JAVAC" --release 27 -encoding UTF-8 -nowarn -d "$tmp/classes" "@$tmp/src.txt" > "$tmp/javac.txt" 2>&1; then
    cat "$tmp/javac.txt" >&2
    echo "check-jvm-array-access: the JVM sources do not compile (see above)" >&2
    exit 2
fi

find "$tmp/classes" -name '*.class' | LC_ALL=C sort > "$tmp/classes.txt"
xargs -d '\n' "$JAVAP" -c -p < "$tmp/classes.txt" > "$tmp/javap.txt" 2>&1

printf '%s\n' "${ALLOW[@]}" > "$tmp/allow.txt"

# One line per array-class checkcast/instanceof: "<class>.<method>\t<op>\t<array class>".
awk '
/^[a-z].*(class|interface) [^ ]+.*\{$/ {
    for (i = 1; i <= NF; i++) if ($i == "class" || $i == "interface") { cls = $(i + 1); break }
    sub(/<.*$/, "", cls)
}
/^  [^ ].*\(.*\)( throws [^;]*)?;$/ { m = $0; sub(/\(.*$/, "", m); n = split(m, parts, " "); m = parts[n] }
/^  static \{\};$/ { m = "<clinit>" }
/: (checkcast|instanceof) / {
    if (match($0, /\/\/ class "?\[([JDI]|Ljava\/lang\/Object;)"?$/)) {
        t = substr($0, RSTART + 9); gsub(/"/, "", t)
        op = ($0 ~ /checkcast/) ? "checkcast" : "instanceof"
        print cls "." m "\t" op "\t" t
    }
}
' "$tmp/javap.txt" | LC_ALL=C sort -u > "$tmp/casts.txt"

awk -F'\t' -v owners="$OWNERS" '
NR == FNR { allow[$0] = 1; next }
{
    meth = $1
    cls = meth; sub(/\.[^.]*$/, "", cls)
    if (cls ~ owners || (meth in allow)) next
    print meth ": " $2 " " $3
}
' "$tmp/allow.txt" "$tmp/casts.txt" > "$tmp/offenders.txt"

# Allow-list entries that no longer match anything are reported (not fatal), so the list stays honest.
cut -f1 "$tmp/casts.txt" | LC_ALL=C sort -u > "$tmp/seen.txt"
stale="$(LC_ALL=C sort -u "$tmp/allow.txt" | LC_ALL=C comm -23 - "$tmp/seen.txt" || true)"
if [[ -n "$stale" ]]; then
    echo "check-jvm-array-access: note: allow-list entries with no array cast left (remove them):" >&2
    echo "$stale" | sed 's/^/  /' >&2
fi

if [[ -s "$tmp/offenders.txt" ]]; then
    cat "$tmp/offenders.txt"
    echo "check-jvm-array-access: $(wc -l < "$tmp/offenders.txt") array cast(s) or test(s) outside eco.runtime.JsArrays" \
         "and the JsArray kernel; read JsArrays through eco.runtime.JsArrays (or allow-list a genuinely internal" \
         "array in this script, with its reason)" >&2
    exit 1
fi
echo "check-jvm-array-access: OK ($(wc -l < "$tmp/classes.txt") classes, $(wc -l < "$tmp/casts.txt") array casts in" \
     "$(cut -f1 "$tmp/casts.txt" | LC_ALL=C sort -u | wc -l) methods)"
