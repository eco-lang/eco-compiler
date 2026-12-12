#!/usr/bin/env bash
# Checks that the Java kernel provides every kernel symbol the compiler emits, with exactly the JVM
# descriptor its MLIR declaration implies (plans/jvm-backend-06-kernel.md, "Done when"; master plan D7).
#
# For every (symbol, signature) in the census kernel TSV, symbol Elm_Kernel_<Module>_<name> must be a
# public static method <name> of class eco.kernel.elm.<Module> whose descriptor is derived from the
# signature exactly as the lowering derives it (runtime/src/codegen/jvm/JvmTypes.cpp descOf,
# JvmSymbols.cpp): i64 -> J (long), f64 -> D (double), i32 -> I (Char code point), i1 -> I (0/1),
# anything else (!eco.value, Bool included) -> Ljava/lang/Object;. The method name is the symbol's
# remainder unescaped (no kernel name needs JvmSymbols' `~XX` escapes), so a kernel named after a
# Java keyword cannot be written in Java and is reported missing. Suffixes such as _Int stay part
# of the name.
#
# Usage: test/scripts/jvm-check-kernel-abi.sh [census.tsv] [classpath]
#   census.tsv  default design_docs/jvm-backend/census/G1-kernels.tsv
#   classpath   a jar or class directory; default $ECO_JVM_CLASSPATH, else build/jvm/eco-runtime.jar
#   JAVAP       default build/toolchain/jdk/bin/javap
# Prints each missing or mismatched method and exits 1 if there is any; exits 0 when all resolve.
# A bash script: run it directly or with bash; under another sh (`sh jvm-check-kernel-abi.sh`) it
# re-executes itself with bash.
if [ -z "${BASH_VERSION:-}" ]; then exec bash "$0" "$@"; fi
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
CENSUS="${1:-$ROOT/design_docs/jvm-backend/census/G1-kernels.tsv}"
CP="${2:-${ECO_JVM_CLASSPATH:-$ROOT/build/jvm/eco-runtime.jar}}"
JAVAP="${JAVAP:-$ROOT/build/toolchain/jdk/bin/javap}"

[[ -f "$CENSUS" ]] || { echo "jvm-check-kernel-abi: no census at $CENSUS" >&2; exit 2; }
[[ -e "$CP" ]] || { echo "jvm-check-kernel-abi: no classes at $CP (build target jvm-runtime)" >&2; exit 2; }
[[ -x "$JAVAP" ]] || { echo "jvm-check-kernel-abi: no javap at $JAVAP" >&2; exit 2; }

tmp="$(mktemp -d "${TMPDIR:-/tmp}/jvm-abi.XXXXXX")"
trap 'rm -rf -- "$tmp"' EXIT

# 1. Expected: lines "Module<TAB>method<TAB>descriptor<TAB>symbol<TAB>signature".
awk -F'\t' '
function jtype(t) {
    gsub(/^ +| +$/, "", t)
    if (t == "i64") return "J"
    if (t == "f64") return "D"
    if (t == "i32") return "I"
    if (t == "i1") return "I"
    return "Ljava/lang/Object;"
}
NR == 1 { next }
$1 ~ /^Elm_Kernel_/ {
    sym = $1
    rest = substr(sym, length("Elm_Kernel_") + 1)
    p = index(rest, "_")
    if (p == 0) { print "BAD\t" sym > "/dev/stderr"; next }
    mod = substr(rest, 1, p - 1)
    name = substr(rest, p + 1)
    sigs = $3
    # Each signature is "(args) -> result (count)"; several may share the field.
    while (match(sigs, /\([^()]*\) -> [^ ;,()]+/)) {
        sig = substr(sigs, RSTART, RLENGTH)
        sigs = substr(sigs, RSTART + RLENGTH)
        op = index(sig, "(")
        cl = index(sig, ")")
        args = substr(sig, op + 1, cl - op - 1)
        res = sig
        sub(/^.*-> /, "", res)
        d = "("
        n = split(args, a, ",")
        for (k = 1; k <= n; k++) if (a[k] ~ /[^ ]/) d = d jtype(a[k])
        d = d ")" jtype(res)
        print mod "\t" name "\t" d "\t" sym "\t" sig
    }
}' "$CENSUS" | sort -u > "$tmp/expected"

# 2. Actual: "Module<TAB>method<TAB>descriptor" for every public static method of each class needed.
: > "$tmp/actual"
for mod in $(cut -f1 "$tmp/expected" | sort -u); do
    cls="eco.kernel.elm.$mod"
    if ! "$JAVAP" -s -p -cp "$CP" "$cls" > "$tmp/javap.$mod" 2>/dev/null; then
        continue
    fi
    awk -v mod="$mod" '
    /^  [a-z].*\(.*\)/ {
        sig = $0
        pubstatic = (sig ~ /(^| )public / && sig ~ / static /)
        name = sig
        sub(/\(.*$/, "", name)
        sub(/^.* /, "", name)
        next
    }
    /^    descriptor: / {
        if (pubstatic) print mod "\t" name "\t" $2
        pubstatic = 0
    }' "$tmp/javap.$mod" >> "$tmp/actual"
done
sort -u -o "$tmp/actual" "$tmp/actual"

# 3. Report.
missing=0
total=0
while IFS=$'\t' read -r mod name desc sym sig; do
    total=$((total + 1))
    if ! grep -qxF "$mod	$name	$desc" "$tmp/actual"; then
        missing=$((missing + 1))
        if [[ ! -s "$tmp/javap.$mod" ]]; then
            why="no class eco.kernel.elm.$mod"
        elif have="$(awk -F'\t' -v m="$mod" -v n="$name" '$1 == m && $2 == n { print $3 }' "$tmp/actual" | paste -sd' ' -)" && [[ -n "$have" ]]; then
            why="descriptor mismatch, have $have"
        else
            why="no public static method $name"
        fi
        echo "MISSING $sym $sig -> eco.kernel.elm.$mod.$name$desc ($why)"
    fi
done < "$tmp/expected"

echo "jvm-check-kernel-abi: $((total - missing))/$total (symbol, signature) pairs resolve ($CENSUS against $CP)"
[[ $missing -eq 0 ]]
