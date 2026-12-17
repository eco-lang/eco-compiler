#!/usr/bin/env bash
# Checks that the Java kernels provide every kernel symbol the compiler emits, with exactly the JVM
# descriptor its MLIR declaration implies (plans/jvm-backend-06-kernel.md, "Done when"; master plan D7;
# phase 2 E1).
#
# For every (symbol, signature) in the census kernel TSV, the symbol is bound by the same table as
# runtime/src/codegen/jvm/JvmSymbols.cpp (kernelBindingRules), in the same order:
#   Elm_Kernel_<Module>_<name>          -> public static eco.kernel.explorations.<jpkg>.<Module>.<name>
#                                          when the elm-explorations table lists <Module> (the
#                                          Elm_Kernel_ rows with a module list, before the catch-all;
#                                          none yet), else eco.kernel.elm.<Module>.<name>
#   Eco_Kernel_<Module>_<name>          -> public static eco.kernel.<lib>.<Module>.<name>, <lib> by the
#                                          module table: eco (Crash GC Hash MVar NativeDriver),
#                                          experimental (Dynamic JsonAuto Tensor), test (TestRunner, eco/test),
#                                          system (the rest, listed)
#   Eco_System_registerManager_<Home>   -> public static eco.kernel.system.Managers.registerManager_<Home>
# (Module is the text up to the first underscore; suffixes such as _Int stay part of the name). Any
# other prefix is reported as UNBOUND. The descriptor is derived from the signature exactly as the
# lowering derives it (runtime/src/codegen/jvm/JvmTypes.cpp descOf, JvmSymbols.cpp): i64 -> J (long),
# f64 -> D (double), i32 -> I (Char code point), i1 -> I (0/1), anything else (!eco.value, Bool
# included) -> Ljava/lang/Object;. The method name is the symbol's remainder unescaped (no kernel name
# needs JvmSymbols' `~XX` escapes), except that a name that is a Java reserved word, `_` or one of
# true, false, null gets `_` appended, as JvmSymbols does (Eco_Kernel_MVar_new -> MVar.new_).
#
# The census TSV has a header line and the columns symbol, programs, signatures (each
# "(args) -> result (count)"; several may share the field), ... (test/jvm/census
# *-kernels.tsv, design_docs/jvm-backend/README.md §7).
#
# Usage: test/scripts/jvm-check-kernel-abi.sh [census.tsv] [classpath]
#   census.tsv  default test/jvm/census/G1-kernels.tsv
#   classpath   a jar or class directory; default $ECO_JVM_CLASSPATH, else build/jvm/eco-runtime.jar
#   JAVAP       default build/toolchain/jdk/bin/javap
# Prints each missing or mismatched method and exits 1 if there is any; exits 0 when all resolve.
# A bash script: run it directly or with bash; under another sh (`sh jvm-check-kernel-abi.sh`) it
# re-executes itself with bash.
if [ -z "${BASH_VERSION:-}" ]; then exec bash "$0" "$@"; fi
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
CENSUS="${1:-$ROOT/test/jvm/census/G1-kernels.tsv}"
CP="${2:-${ECO_JVM_CLASSPATH:-$ROOT/build/jvm/eco-runtime.jar}}"
JAVAP="${JAVAP:-$ROOT/build/toolchain/jdk/bin/javap}"

[[ -f "$CENSUS" ]] || { echo "jvm-check-kernel-abi: no census at $CENSUS" >&2; exit 2; }
[[ -e "$CP" ]] || { echo "jvm-check-kernel-abi: no classes at $CP (build target jvm-runtime)" >&2; exit 2; }
[[ -x "$JAVAP" ]] || { echo "jvm-check-kernel-abi: no javap at $JAVAP" >&2; exit 2; }

tmp="$(mktemp -d "${TMPDIR:-/tmp}/jvm-abi.XXXXXX")"
trap 'rm -rf -- "$tmp"' EXIT

# 1. Expected: lines "class<TAB>method<TAB>descriptor<TAB>symbol<TAB>signature" (class is the Java
#    binary name); unbound symbols go to $tmp/unbound.
awk -F'\t' -v unbound="$tmp/unbound" '
function jtype(t) {
    gsub(/^ +| +$/, "", t)
    if (t == "i64") return "J"
    if (t == "f64") return "D"
    if (t == "i32") return "I"
    if (t == "i1") return "I"
    return "Ljava/lang/Object;"
}
# A Java reserved word, `_` or literal as a method name gets `_` appended (JvmSymbols.cpp
# isJavaReservedWord): Eco_Kernel_MVar_new -> MVar.new_.
function javaName(n) {
    return (n in reserved) ? n "_" : n
}
# Sets cls and name for symbol sym by the binding table; returns 0 when no row matches.
function bind(sym,    rest, p) {
    if (index(sym, "Elm_Kernel_") == 1) { rest = substr(sym, 12); pkg = "eco.kernel.elm." }
    else if (index(sym, "Eco_Kernel_") == 1) { rest = substr(sym, 12); pkg = "" }
    else if (index(sym, "Eco_System_registerManager_") == 1) {
        rest = substr(sym, 28)
        if (rest == "") return 0
        cls = "eco.kernel.system.Managers"; name = javaName("registerManager_" rest)
        return 1
    } else return 0
    p = index(rest, "_")
    if (p <= 1 || p == length(rest)) return 0
    # The elm-explorations rows (JvmSymbols.cpp) come before the Elm_Kernel_ catch-all.
    if (pkg == "eco.kernel.elm." && (substr(rest, 1, p - 1) in explPkg)) pkg = explPkg[substr(rest, 1, p - 1)]
    if (pkg == "") {
        # The module table (JvmSymbols.cpp): a module in no row is unbound.
        if (!(substr(rest, 1, p - 1) in ecoPkg)) return 0
        pkg = ecoPkg[substr(rest, 1, p - 1)]
    }
    cls = pkg substr(rest, 1, p - 1)
    name = javaName(substr(rest, p + 1))
    return 1
}
BEGIN {
    n = split("Crash GC Hash MVar NativeDriver", m, " ")
    for (i = 1; i <= n; i++) ecoPkg[m[i]] = "eco.kernel.eco."
    n = split("Bitmap ChildProcess Dom FileSystem FNV HttpServer HttpStream SeqDictTrie Socket Stream System " \
              "Terminal Tls WebSocket", m, " ")
    for (i = 1; i <= n; i++) ecoPkg[m[i]] = "eco.kernel.system."
    n = split("Dynamic JsonAuto Tensor", m, " ")
    for (i = 1; i <= n; i++) ecoPkg[m[i]] = "eco.kernel.experimental."
    n = split("TestRunner", m, " ")
    for (i = 1; i <= n; i++) ecoPkg[m[i]] = "eco.kernel.test."
    # The elm-explorations rows of the Elm_Kernel_ prefix (JvmSymbols.cpp), one line per package:
    #   n = split("<Module> ...", m, " ")
    #   for (i = 1; i <= n; i++) explPkg[m[i]] = "eco.kernel.explorations.<jpkg>."
    # (test/scripts/jvm-check-kernel-table.py compares these lines with the cpp rows).
    n = split("MJS", m, " ")
    for (i = 1; i <= n; i++) explPkg[m[i]] = "eco.kernel.explorations.linearalgebra."
    n = split("WebGL Texture", m, " ")
    for (i = 1; i <= n; i++) explPkg[m[i]] = "eco.kernel.explorations.webgl."
    n = split("Test HtmlAsJson", m, " ")
    for (i = 1; i <= n; i++) explPkg[m[i]] = "eco.kernel.explorations.test."
    n = split("Markdown", m, " ")
    for (i = 1; i <= n; i++) explPkg[m[i]] = "eco.kernel.explorations.markdown."
    n = split("Benchmark", m, " ")
    for (i = 1; i <= n; i++) explPkg[m[i]] = "eco.kernel.explorations.benchmark."
    n = split("abstract assert boolean break byte case catch char class const continue default do double " \
              "else enum extends final finally float for goto if implements import instanceof int interface " \
              "long native new package private protected public return short static strictfp super switch " \
              "synchronized this throw throws transient try void volatile while _ true false null", w, " ")
    for (k = 1; k <= n; k++) reserved[w[k]] = 1
}
NR == 1 { next }
$1 != "" {
    sym = $1
    if (!bind(sym)) { print sym > unbound; next }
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
        print cls "\t" name "\t" d "\t" sym "\t" sig
    }
}' "$CENSUS" | sort -u > "$tmp/expected"

# 2. Actual: "class<TAB>method<TAB>descriptor" for every public static method of each class needed.
: > "$tmp/actual"
for cls in $(cut -f1 "$tmp/expected" | sort -u); do
    if ! "$JAVAP" -s -p -cp "$CP" "$cls" > "$tmp/javap.$cls" 2>/dev/null; then
        continue
    fi
    awk -v cls="$cls" '
    /^  [a-z].*\(.*\)/ {
        sig = $0
        pubstatic = (sig ~ /(^| )public / && sig ~ / static /)
        name = sig
        sub(/\(.*$/, "", name)
        sub(/^.* /, "", name)
        next
    }
    /^    descriptor: / {
        if (pubstatic) print cls "\t" name "\t" $2
        pubstatic = 0
    }' "$tmp/javap.$cls" >> "$tmp/actual"
done
sort -u -o "$tmp/actual" "$tmp/actual"

# 3. Report.
missing=0
total=0
if [[ -s "$tmp/unbound" ]]; then
    while read -r sym; do
        total=$((total + 1))
        missing=$((missing + 1))
        echo "UNBOUND $sym (no row of the kernel binding table matches; see JvmSymbols.cpp kernelBindingRules)"
    done < <(sort -u "$tmp/unbound")
fi
while IFS=$'\t' read -r cls name desc sym sig; do
    total=$((total + 1))
    if ! grep -qxF "$cls	$name	$desc" "$tmp/actual"; then
        missing=$((missing + 1))
        if [[ ! -s "$tmp/javap.$cls" ]]; then
            why="no class $cls"
        elif have="$(awk -F'\t' -v c="$cls" -v n="$name" '$1 == c && $2 == n { print $3 }' "$tmp/actual" | paste -sd' ' -)" && [[ -n "$have" ]]; then
            why="descriptor mismatch, have $have"
        else
            why="no public static method $name"
        fi
        echo "MISSING $sym $sig -> $cls.$name$desc ($why)"
    fi
done < "$tmp/expected"

echo "jvm-check-kernel-abi: $((total - missing))/$total (symbol, signature) pairs resolve ($CENSUS against $CP)"

# 4. The kernel twin table (design_docs/jvm-backend/closures-and-calls.md §14): every row's original and twin
#    are public static methods of its class with those descriptors (the table is the runtime jar's
#    META-INF/eco/kernel-twins.tsv; KERNEL_TWINS=<file> checks another one against $CP).
twins_bad=0
twins_total=0
twins="${KERNEL_TWINS:-}"
if [[ -z "$twins" && "$CP" == *.jar ]]; then
    JAR="${JAR:-$(dirname "$JAVAP")/jar}"
    mkdir -p "$tmp/res"
    if (cd "$tmp/res" && "$JAR" --extract --file "$(cd "$(dirname "$CP")" && pwd)/$(basename "$CP")" \
            META-INF/eco/kernel-twins.tsv) 2>/dev/null && [[ -f "$tmp/res/META-INF/eco/kernel-twins.tsv" ]]; then
        twins="$tmp/res/META-INF/eco/kernel-twins.tsv"
    fi
fi
if [[ -n "$twins" ]]; then
    : > "$tmp/twin-actual"
    for owner in $(grep -v '^#' "$twins" | cut -f1 | sort -u); do
        cls="${owner//\//.}"
        "$JAVAP" -s -p -cp "$CP" "$cls" 2>/dev/null | awk -v cls="$owner" '
        /^  [a-z].*\(.*\)/ {
            sig = $0
            pubstatic = (sig ~ /(^| )public / && sig ~ / static /)
            name = sig
            sub(/\(.*$/, "", name)
            sub(/^.* /, "", name)
            next
        }
        /^    descriptor: / {
            if (pubstatic) print cls "\t" name "\t" $2
            pubstatic = 0
        }' >> "$tmp/twin-actual"
    done
    while IFS=$'\t' read -r owner name desc tname tdesc; do
        [[ -z "$owner" || "$owner" == \#* ]] && continue
        twins_total=$((twins_total + 1))
        for m in "$name	$desc" "$tname	$tdesc"; do
            if ! grep -qxF "$owner	$m" "$tmp/twin-actual"; then
                twins_bad=$((twins_bad + 1))
                echo "TWIN-MISSING $owner.${m/	/} (kernel twin table row $owner $name $tname)"
            fi
        done
    done < "$twins"
    echo "jvm-check-kernel-abi: $twins_total kernel twin rows, $twins_bad missing methods ($twins against $CP)"
else
    echo "jvm-check-kernel-abi: no kernel twin table in $CP"
fi
[[ $missing -eq 0 && $twins_bad -eq 0 ]]
