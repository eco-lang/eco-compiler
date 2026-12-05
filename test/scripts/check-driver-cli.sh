#!/bin/sh
# Command-line checks of the eco-boot-native driver that need no Elm program.
#
#   usage: check-driver-cli.sh <repo-root> <build-dir>
#
# Each check asserts the correct behaviour. A check marked XFAIL reproduces an open defect from
# cpp-review-bugs.md: it passes while the defect reproduces and fails as XPASS once it does not
# (the defect looks fixed: drop the mark); ECO_TEST_XFAIL=strict makes it fail on today's code.
set -eu

ROOT=${1:?usage: check-driver-cli.sh <repo-root> <build-dir>}
BUILD=${2:?usage: check-driver-cli.sh <repo-root> <build-dir>}
DRIVER="$BUILD/runtime/src/codegen/eco-boot-native"
WORK="$BUILD/test/driver-cli"
rm -rf "$WORK"
mkdir -p "$WORK"
ulimit -c 0

failed=0
# result <name> <xfail: 0|1> <ok: 0|1> <what was seen>
result() {
    name=$1; xfail=$2; ok=$3; seen=$4
    if [ "$xfail" = 1 ] && [ "${ECO_TEST_XFAIL:-}" != strict ]; then
        if [ "$ok" = 1 ]; then
            echo "FAIL driver-cli/$name: XPASS ($seen) -- the defect looks fixed; drop its XFAIL mark"
            failed=$((failed + 1))
        else
            echo "XFAIL driver-cli/$name: $seen"
        fi
    elif [ "$ok" = 1 ]; then
        echo "PASS driver-cli/$name"
    else
        echo "FAIL driver-cli/$name: $seen"
        failed=$((failed + 1))
    fi
}

# RB-780 (cpp-review-bugs.md "eco-boot CLI edge cases", fixed 2026-10-30): --emit=mlir on a .mlir
# input must print MLIR on stdout or refuse with an error. It used to skip the Elm-only EmitMLIR return
# and fall into the executable path, linking an executable into a file named "-" and exiting 0; it now
# refuses.
d="$WORK/emit-mlir"
mkdir -p "$d"
rc=0
( cd "$d" && "$DRIVER" --emit=mlir "$ROOT/test/codegen/arithmetic_bitwise.mlir" > out 2> err ) || rc=$?
if [ -e "$d/-" ]; then
    result emit-mlir-on-mlir-input 0 0 "exit $rc; linked an executable into a file named '-'"
elif [ "$rc" -eq 0 ] && grep -q 'module' "$d/out"; then
    result emit-mlir-on-mlir-input 0 1 "printed MLIR"
elif [ "$rc" -ne 0 ] && [ -s "$d/err" ]; then
    result emit-mlir-on-mlir-input 0 1 "refused with an error"
else
    result emit-mlir-on-mlir-input 0 0 "exit $rc; no MLIR on stdout and no error"
fi
rm -f "$d/-"

# plans/native-options-tidy-up.md step 1.7: object output is split into partitions and joined by a
# relocatable link (eco::relocatableLink), and an explicit --split-codegen is used as given, but never
# above one partition per function. --split-min-functions=1 lets this small program split. Each object
# must link into an executable whose output, the program's `[eco.dbg]` lines on stderr, is the unsplit
# build's (the GC statistics on stdout hold timings, which differ from run to run).
d="$WORK/split-object"
mkdir -p "$d"
fixture="$ROOT/test/codegen/order_from_sign.mlir"
for cfg in plain:1 split:3 many:1000000; do
    n=${cfg%%:*}
    k=${cfg#*:}
    rc=0
    "$DRIVER" "$fixture" --split-min-functions=1 --emit=obj --internalize-keep=eco_main,__eco_init_globals \
        --split-codegen="$k" -o "$d/$n.o" > "$d/$n.lower" 2>&1 || rc=$?
    [ "$rc" -eq 0 ] && { "$DRIVER" "$d/$n.o" -o "$d/$n.exe" > "$d/$n.link" 2>&1 || rc=$?; }
    [ "$rc" -eq 0 ] && { "$d/$n.exe" > /dev/null 2> "$d/$n.err" || rc=$?; }
    grep '^\[eco.dbg\]' "$d/$n.err" > "$d/$n.out" || true
    echo "$rc" > "$d/$n.rc"
done
for n in split many; do
    if [ "$(cat "$d/$n.rc")" -ne 0 ] || [ "$(cat "$d/plain.rc")" -ne 0 ]; then
        result "split-object-$n" 0 0 "exit $(cat "$d/$n.rc") (unsplit: exit $(cat "$d/plain.rc"))"
    elif ! grep -q 'Relocatable link' "$d/$n.lower"; then
        result "split-object-$n" 0 0 "the object was not split (no relocatable link)"
    elif [ ! -s "$d/plain.out" ] || ! cmp -s "$d/$n.out" "$d/plain.out"; then
        result "split-object-$n" 0 0 "its output differs from the unsplit build's, or there is none"
    else
        result "split-object-$n" 0 1 "linked and ran as the unsplit build"
    fi
done

# A whole-input manifest cannot identify custom --internalize-keep root sets.
# In particular, never let the new unsplit-object publication path cache one
# custom root set and silently hand it to another invocation.
d="$WORK/custom-roots-cache"
mkdir -p "$d"
rc=0
ECO_REPORT_OBJ_CACHE="$d/report.tsv" "$DRIVER" "$ROOT/test/codegen/order_from_sign.mlir" \
    --emit=obj --internalize-keep=eco_main,__eco_init_globals --split-codegen=1 \
    --object-cache=true --object-cache-directory="$d/store" -o "$d/roots.o" \
    > "$d/lower.log" 2>&1 || rc=$?
if [ "$rc" -eq 0 ] && ! grep -q '^manifest' "$d/report.tsv" 2>/dev/null; then
    result custom-roots-cache 0 1 "custom roots bypass unkeyed whole-input manifests"
else
    result custom-roots-cache 0 0 "exit $rc or manifest reuse enabled without root-set key"
fi
if [ "$failed" -ne 0 ]; then
    echo "driver-cli: $failed FAILED"
    exit 1
fi
echo "driver-cli: all passed"
