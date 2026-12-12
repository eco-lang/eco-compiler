#!/usr/bin/env bash
# jvm-compare-pipelines.sh — the structural gates of plans/jvm-phase3-05-conversion.md and 06: for
# every input, a reference eco-jvmc (--reference BIN: a saved earlier build, e.g. the last one with
# the bridge) and the current one (--jvmc BIN) each build a jar; their --emit-map symbol maps must be
# identical, their member lists identical (jvm-compare-lowerings.py), and the report gives total
# code size (gate: <= 102%), the largest method (gate: <= 60,000 bytes), the size distribution and
# the methods that grew most. --reference-args passes extra arguments to the reference only.
#
# Inputs (--set, default corpus,fixtures,compiler): the JVM corpus (build/test-jvm/corpus/jvm), the
# eco-dialect fixtures (test/codegen, test/span-codegen, test/jvm/lowering, test/max) and the
# compiler's own MLIR (M1). Jars are built without --bundle-runtime.
# Usage: jvm-compare-pipelines.sh --reference BIN [--reference-args "..."] [--jvmc BIN] [--jobs N]
#                                 [--out DIR] [--set ...]
set -u
repo="$(cd "$(dirname "$0")/../.." && pwd)"
jvmc="$repo/build/runtime/src/codegen/jvm/eco-jvmc"
ref=""
ref_args=""
jobs=8
out="/tmp/jvm-compare-pipelines"
sets="corpus,fixtures,compiler"
while [ $# -gt 0 ]; do
    case "$1" in
        --jvmc) jvmc="$2"; shift ;;
        --reference) ref="$2"; shift ;;
        --reference-args) ref_args="$2"; shift ;;
        --jobs) jobs="$2"; shift ;;
        --out) out="$2"; shift ;;
        --set) sets="$2"; shift ;;
        *) echo "unknown argument: $1" >&2; exit 2 ;;
    esac
    shift
done
[ -n "$ref" ] || { echo "jvm-compare-pipelines: --reference BIN is required" >&2; exit 2; }
mkdir -p "$out/work"
list="$out/inputs.txt"
: > "$list"
case ",$sets," in *,corpus,*)
    find "$repo/build/test-jvm/corpus/jvm" -name '*.mlir' ! -name '*.gen.mlir' ! -name '*.ecoc.mlir' | sort >> "$list" ;;
esac
case ",$sets," in *,fixtures,*)
    for d in codegen span-codegen jvm/lowering max; do
        find "$repo/test/$d" -maxdepth 1 -name '*.mlir' | sort >> "$list"
    done ;;
esac
case ",$sets," in *,compiler,*)
    m1="$repo/build/compiler/build-jvm/bin/eco-compiler-jvm.mlir"
    [ -f "$m1" ] && echo "$m1" >> "$list" ;;
esac

one() {
    local in="$1" key dir ra rb
    key="$(echo "$in" | sed "s|^$repo/||; s|/|__|g")"
    dir="$out/work/$key"
    mkdir -p "$dir"
    # shellcheck disable=SC2086
    "$ref" "$in" $ref_args -o "$dir/ref.jar" --emit-map "$dir/ref.map" > "$dir/ref.err" 2>&1
    ra=$?
    "$jvmc" "$in" -o "$dir/new.jar" --emit-map "$dir/new.map" > "$dir/new.err" 2>&1
    rb=$?
    if [ $ra -ne 0 ] && [ $rb -ne 0 ]; then
        echo "both-rejected $in"
    elif [ $ra -ne 0 ] || [ $rb -ne 0 ]; then
        echo "DIFF $in exit reference=$ra new=$rb: $(head -c 300 "$dir/new.err" | tr '\n' ' ')"
    elif ! cmp -s "$dir/ref.map" "$dir/new.map"; then
        echo "DIFF $in symbol maps differ"
    else
        echo "built $in"
        printf '%s\t%s\t%s\n' "$key" "$dir/ref.jar" "$dir/new.jar" >> "$out/pairs.$$.tsv"
    fi
}
export -f one
export jvmc ref ref_args out repo

rm -f "$out"/pairs.*.tsv
xargs -a "$list" -P "$jobs" -I{} bash -c 'one "$@"' _ {} > "$out/report.txt"
sort -o "$out/report.txt" "$out/report.txt"
cat "$out"/pairs.*.tsv 2>/dev/null | sort > "$out/pairs.tsv"
rm -f "$out"/pairs.*.tsv
n=$(wc -l < "$list")
built=$(grep -c '^built ' "$out/report.txt")
both=$(grep -c '^both-rejected ' "$out/report.txt")
diff=$(grep -c '^DIFF ' "$out/report.txt")
echo "jvm-compare-pipelines: $n inputs: $built built by both with equal symbol maps, $both rejected by both, $diff different"
grep '^DIFF ' "$out/report.txt" | head -20
python3 "$repo/test/scripts/jvm-compare-lowerings.py" --pairs "$out/pairs.tsv" --report "$out/sizes.txt"
rc=$?
[ "$diff" -eq 0 ] && [ $rc -eq 0 ]
