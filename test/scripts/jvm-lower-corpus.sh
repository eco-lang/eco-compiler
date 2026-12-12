#!/usr/bin/env bash
# Lower every G1 program of the JVM corpus with eco-jvmc and report counts by first error line
# (plans/jvm-backend-05-lowering.md, M5). With --run, also run each jar on the pinned JDK with
# -Xverify:all and a timeout, count exit codes, and do a quick check of the output against the
# test's `-- CHECK:` lines (CHECK/CHECK-NEXT in order as substrings, CHECK-DAG anywhere,
# CHECK-NOT nowhere). The real E2E runner with full directive matching is sub-plan 07's.
#
# Usage: test/scripts/jvm-lower-corpus.sh [--run] [--jobs N] [--timeout SEC]
#            [--corpus DIR] [--manifest FILE] [--out DIR] [--filter REGEX]
#            [--eco-jvmc PATH] [--runtime-jar PATH] [--java PATH]
#
# Results: <out>/results.tsv (suite, test, lower, run, check, first error), <out>/summary.txt,
# and per test <out>/<suite>/<Test>.{jar,lower.err,run.out}.
set -u
root="$(cd "$(dirname "$0")/../.." && pwd)"
corpus="$root/build/test-jvm/corpus/jvm"
manifest="$root/test/jvm/manifest.tsv"
out="$root/build/test-jvm/lower"
ecojvmc="$root/build/runtime/src/codegen/jvm/eco-jvmc"
rtjar="$root/build/jvm/eco-runtime.jar"
java="$root/build/toolchain/jdk/bin/java"
run=0
jobs=8
timeout_s=60
filter=""
while [ $# -gt 0 ]; do
    case "$1" in
        --run) run=1 ;;
        --jobs) jobs="$2"; shift ;;
        --timeout) timeout_s="$2"; shift ;;
        --corpus) corpus="$2"; shift ;;
        --manifest) manifest="$2"; shift ;;
        --out) out="$2"; shift ;;
        --filter) filter="$2"; shift ;;
        --eco-jvmc) ecojvmc="$2"; shift ;;
        --runtime-jar) rtjar="$2"; shift ;;
        --java) java="$2"; shift ;;
        -h|--help) sed -n '2,15p' "$0"; exit 0 ;;
        *) echo "jvm-lower-corpus: unknown argument $1" >&2; exit 2 ;;
    esac
    shift
done
mkdir -p "$out"
# The quick output check (see the header).
cat > "$out/check.py" <<'PY'
import re, sys
src, outp = sys.argv[1], sys.argv[2]
lines = open(outp, encoding="utf-8", errors="replace").read().split("\n")
pos = 0
ok = True
for l in open(src, encoding="utf-8", errors="replace"):
    m = re.match(r"\s*--\s*(CHECK(?:-NEXT|-DAG|-NOT)?):\s?(.*?)\s*$", l)
    if not m:
        continue
    kind, pat = m.group(1), m.group(2)
    if kind == "CHECK-NOT":
        if any(pat in x for x in lines):
            ok = False
    elif kind == "CHECK-DAG":
        if not any(pat in x for x in lines):
            ok = False
    else:
        while pos < len(lines) and pat not in lines[pos]:
            pos += 1
        if pos >= len(lines):
            ok = False
            break
        pos += 1
sys.exit(0 if ok else 1)
PY
list="$out/list.tsv"
awk -F'\t' -v f="$filter" '$3 == "G1" && (f == "" || ($1 "/" $2) ~ f) { print $1 "\t" $2 }' "$manifest" > "$list"

one() {
    local suite="$1" test="$2"
    local d="$out/$suite"
    mkdir -p "$d"
    local mlir="$corpus/$suite/$test.mlir" jar="$d/$test.jar" err="$d/$test.lower.err"
    local lower run_status="-" check="-" first=""
    if [ ! -f "$mlir" ]; then
        printf '%s\t%s\tmissing\t-\t-\tno corpus file\n' "$suite" "$test"
        return
    fi
    rm -f "$jar"
    if "$ecojvmc" "$mlir" -o "$jar" > "$err" 2>&1; then
        lower=ok
    else
        lower=fail
        first="$(grep -m1 -v '^eco-jvmc: warning' "$err" | cut -c1-300)"
        [ -z "$first" ] && first="(no message)"
    fi
    if [ "$run" = 1 ] && [ "$lower" = ok ]; then
        local o="$d/$test.run.out"
        timeout -k 5 "$timeout_s" "$java" -Xverify:all -Xmx1g -XX:+UseSerialGC -XX:TieredStopAtLevel=1 -cp "$rtjar:$jar" eco.program.Main > "$o" 2>&1
        local rc=$?
        run_status="exit$rc"
        [ "$rc" = 124 ] && run_status=timeout
        if grep -q 'java.lang.VerifyError\|java.lang.ClassFormatError' "$o"; then
            run_status=verify
            first="$(grep -m1 -E 'VerifyError|ClassFormatError' "$o" | cut -c1-300)"
        elif grep -q 'NoSuchMethodError\|NoClassDefFoundError' "$o"; then
            [ -z "$first" ] && first="$(grep -m1 -oE '(NoSuchMethodError|NoClassDefFoundError)[^)]*\)?' "$o" | cut -c1-300)"
        elif [ "$rc" != 0 ]; then
            [ -z "$first" ] && first="$(grep -m1 -E 'Exception|Error' "$o" | cut -c1-300)"
        fi
        local src="$root/test/$suite/src/$test.elm"
        if [ -f "$src" ]; then
            if python3 "$out/check.py" "$src" "$o"
            then check=pass; else check=fail; fi
        fi
    fi
    printf '%s\t%s\t%s\t%s\t%s\t%s\n' "$suite" "$test" "$lower" "$run_status" "$check" "$first"
}
export -f one
export out corpus ecojvmc rtjar java run timeout_s root

results="$out/results.tsv"
tr '\t' ' ' < "$list" | xargs -P "$jobs" -n 2 bash -c 'one "$0" "$1"' | sort > "$results"

{
    echo "programs: $(wc -l < "$list")"
    awk -F'\t' '{ n[$3]++ } END { for (k in n) printf "lower %s: %d\n", k, n[k] }' "$results" | sort
    if [ "$run" = 1 ]; then
        awk -F'\t' '$3 == "ok" { n[$4]++ } END { for (k in n) printf "run %s: %d\n", k, n[k] }' "$results" | sort
        awk -F'\t' '$3 == "ok" { n[$5]++ } END { for (k in n) printf "check %s: %d\n", k, n[k] }' "$results" | sort
    fi
    echo
    echo "first error lines (count, normalised):"
    awk -F'\t' '$6 != "" { print $6 }' "$results" \
        | sed -E 's/ in @[^ ]+//; s/@[A-Za-z0-9_$]+/@F/g; s/[0-9]+/N/g' | sort | uniq -c | sort -rn
} | tee "$out/summary.txt"
