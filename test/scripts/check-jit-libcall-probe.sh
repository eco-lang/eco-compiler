#!/bin/sh
# Every LLVM intrinsic op the lowering creates is covered by the JIT libcall probe
# (runtime/src/jit/symbols/LibcallProbe.cpp; plans/eco-run-jit-03-symbol-table.md, M18 (b)).
#
# The intrinsic ops are the classes of MLIR's LLVMIntrinsicOps.h.inc; the ops the lowering creates
# are the `LLVM::<Name>Op` references under runtime/src/codegen. Each one in both sets needs a line
# `; probe-op: <Name>Op <intrinsic>` in the probe, and <intrinsic> must be called in the probe IR
# (`-` for an intrinsic that emits no machine code).
#
# Usage: check-jit-libcall-probe.sh <repo-root> <path of mlir/Dialect/LLVMIR/LLVMIntrinsicOps.h.inc>
# Exit 0 = covered, 1 = an op is not covered, 2 = bad arguments.
root=$1
inc=$2
probe=${ECO_LIBCALL_PROBE:-$root/runtime/src/jit/symbols/LibcallProbe.cpp}
[ -f "$inc" ] || { echo "check-jit-libcall-probe: no intrinsic op header '$inc'"; exit 2; }
[ -f "$probe" ] || { echo "check-jit-libcall-probe: no probe '$probe'"; exit 2; }
tmp=$(mktemp -d "${TMPDIR:-/tmp}/check-jit-libcall-probe.XXXXXX") || exit 2
trap 'rm -rf "$tmp"' EXIT
sed -n 's/^class \([A-Za-z0-9]*Op\) : public ::mlir::Op<.*/\1/p' "$inc" | sort -u > "$tmp/intrinsic"
find "$root/runtime/src/codegen" \( -name '*.cpp' -o -name '*.h' -o -name '*.hpp' \) -exec \
    grep -ohE 'LLVM::[A-Z][A-Za-z0-9]*Op([^A-Za-z0-9_]|$)' {} + |
    sed -E 's/^LLVM::([A-Za-z0-9]*Op).*/\1/' | sort -u > "$tmp/used"
comm -12 "$tmp/intrinsic" "$tmp/used" > "$tmp/needed"
sed -n 's/^; probe-op: \([A-Za-z0-9]*Op\) .*/\1/p' "$probe" | sort -u > "$tmp/covered"
found=0
for op in $(comm -23 "$tmp/needed" "$tmp/covered"); do
    echo "check-jit-libcall-probe: the lowering creates LLVM::$op, which $probe does not cover;"
    echo "  add '; probe-op: $op <intrinsic>' and a call of <intrinsic> to its probe IR"
    found=1
done
for intr in $(sed -n 's/^; probe-op: [A-Za-z0-9]*Op \(llvm\.[A-Za-z0-9.]*\).*/\1/p' "$probe"); do
    if ! grep -q "call .*@$intr[.(]" "$probe"; then
        echo "check-jit-libcall-probe: $probe lists $intr but its probe IR never calls it"
        found=1
    fi
done
[ $found = 0 ] && echo "check-jit-libcall-probe: $(wc -l < "$tmp/needed" | tr -d ' ') intrinsic ops, all probed"
exit $found
