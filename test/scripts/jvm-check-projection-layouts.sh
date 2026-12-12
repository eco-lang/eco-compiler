#!/usr/bin/env bash
# Checks that every heap-shape projection of a program compiled under the JVM profile names its
# layout (JVM_CGEN_009, plans/jvm-phase3-01-layout-attribute.md): each `eco.project.record`,
# `eco.project.custom`, `eco.project.tuple2` and `eco.project.tuple3` must carry `layout` (printed
# `<layout = [k, ...]>`). Under the profile's `projectionLayouts` switch a projection without it is
# a compiler bug.
#
# Usage: test/scripts/jvm-check-projection-layouts.sh <path>...
#   <path> is a corpus directory (every <Test>.mlir bytecode below it, recursively; the runner's
#   <Test>.gen.mlir and <Test>.ecoc.mlir siblings are not inputs) or one .mlir file (bytecode or
#   text). Each input is dumped to pretty text with `ecoc --emit=mlir` (which prints to stderr and
#   also verifies, so a layout that disagrees with its op is a failure too); a corpus .mlir whose
#   .ecoc.mlir sibling is newer than it reuses that dump.
#
# Prints, per kind, the projections with and without a layout, and every input that has one
# without (with its first offending line). Exit 0 when none lacks it, 1 otherwise, 2 on a usage or
# tool error (an input that ecoc rejects is counted as a failure, exit 1).
#
# Environment: ECOC (default <repo>/build/runtime/src/codegen/ecoc), JOBS (default 6).
set -euo pipefail

REPO="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
ECOC="${ECOC:-$REPO/build/runtime/src/codegen/ecoc}"
JOBS="${JOBS:-6}"
[ $# -ge 1 ] || { sed -n '2,20p' "$0" >&2; exit 2; }
[ -x "$ECOC" ] || { echo "missing tool: $ECOC" >&2; exit 2; }
export ECOC

TMP="$(mktemp -d /tmp/jvm-check-layouts.XXXXXX)"
trap 'rm -rf "$TMP"' EXIT
export TMP

# One input: writes "<file>\t<kind>\t<with>\t<without>" lines for the four kinds, or
# "<file>\tECOC-FAIL\t0\t0", and the first offending line to $TMP/bad.<n>.
check_one() {
    local f="$1" n="$2" txt sib
    sib="${f%.mlir}.ecoc.mlir"
    if [ -s "$sib" ] && [ "$sib" -nt "$f" ]; then
        txt="$sib"
    else
        txt="$TMP/$n.txt"
        if ! "$ECOC" --emit=mlir "$f" > /dev/null 2> "$txt"; then
            printf '%s\tECOC-FAIL\t0\t0\n' "$f"
            { echo "$f:"; head -3 "$txt"; } > "$TMP/bad.$n"
            return 0
        fi
    fi
    awk -v f="$f" -v bad="$TMP/bad.$n" '
        match($0, /eco\.project\.(record|custom|tuple2|tuple3) /) {
            k = substr($0, RSTART + 12, RLENGTH - 13)
            if (match($0, / <\{?layout = (\[|array<i8:)/) > 0) w[k]++
            else { wo[k]++; if (!seen++) print f ": " $0 > bad }
        }
        END {
            split("record custom tuple2 tuple3", ks, " ")
            for (i = 1; i <= 4; i++) printf "%s\t%s\t%d\t%d\n", f, ks[i], w[ks[i]] + 0, wo[ks[i]] + 0
        }' "$txt"
    [ "$txt" = "$sib" ] || rm -f "$txt"
}
export -f check_one

: > "$TMP/inputs"
for p in "$@"; do
    if [ -d "$p" ]; then
        find "$p" -name '*.mlir' ! -name '*.gen.mlir' ! -name '*.ecoc.mlir' ! -name '.*' | sort >> "$TMP/inputs"
    elif [ -f "$p" ]; then
        echo "$p" >> "$TMP/inputs"
    else
        echo "no such input: $p" >&2; exit 2
    fi
done
total=$(wc -l < "$TMP/inputs")
[ "$total" -gt 0 ] || { echo "no .mlir inputs under: $*" >&2; exit 2; }

awk '{print $0 "\t" NR}' "$TMP/inputs" | xargs -P "$JOBS" -d '\n' -n 1 bash -c 'IFS=$'"'"'\t'"'"' read -r f n <<< "$0"; check_one "$f" "$n"' > "$TMP/results"

awk -F'\t' -v total="$total" -v tmp="$TMP" '
    $2 == "ECOC-FAIL" { fail[$1] = 1; next }
    { w[$2] += $3; wo[$2] += $4; if ($4 > 0) bad[$1] += $4 }
    END {
        printf "inputs: %d\n", total
        printf "%-8s %10s %10s\n", "kind", "layout", "missing"
        split("record custom tuple2 tuple3", ks, " ")
        for (i = 1; i <= 4; i++) { printf "%-8s %10d %10d\n", ks[i], w[ks[i]], wo[ks[i]]; tw += w[ks[i]]; two += wo[ks[i]] }
        printf "%-8s %10d %10d\n", "total", tw, two
        nf = 0; for (f in fail) { printf "ECOC FAILED: %s\n", f; nf++ }
        nb = 0; for (f in bad) { printf "MISSING LAYOUT (%d): %s\n", bad[f], f; nb++ }
        exit (nf + nb > 0) ? 1 : 0
    }' "$TMP/results" || {
    for b in "$TMP"/bad.*; do [ -s "$b" ] && head -3 "$b"; done 2>/dev/null | head -40 || true
    exit 1
}
