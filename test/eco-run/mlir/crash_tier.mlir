// eco-run tiering crash fixture (plans/eco-run-tiering-08-tooling.md). Run with
// ECO_JIT_UNIT_MAX_OPS=0 (one function per unit), ECO_FP_LEAF=0, --speculate=off and tiering
// forced (ECO_RUN_TIER=on ECO_RUN_TIER_HOT_MS=0: every unit is tiered up as soon as it is
// published). %mode in main: 0 = crash in tier-1 code (Crash_probe, called again long after its
// unit was tiered), 1 = crash in tier-0 code after its slot was redirected (Crash_spin's own live
// frame; the test makes this file with sed). The loop gives the tier-up of the one-function units
// the time it needs: about 2 s at -O0, against milliseconds.
module {
  llvm.mlir.global internal @sink(0 : i64) : i64
  // Returns %a, or loads through address %a when it is 0 (the address comes from the argument,
  // so no level can fold the load away).
  llvm.func @Crash_probe(%a: i64) -> i64 attributes {passthrough = ["noinline"]} {
    %zero = llvm.mlir.constant(0 : i64) : i64
    %bad = llvm.icmp "eq" %a, %zero : i64
    llvm.cond_br %bad, ^load, ^ok
  ^load:
    %p = llvm.inttoptr %a : i64 to !llvm.ptr
    %v = llvm.load volatile %p : !llvm.ptr -> i64
    llvm.return %v : i64
  ^ok:
    llvm.return %a : i64
  }
  // Counts %n down with a volatile store per step, then loads through address 0 when %crash is
  // not 0, else returns 0.
  llvm.func @Crash_spin(%n: i64, %crash: i64) -> i64 attributes {passthrough = ["noinline"]} {
    %zero = llvm.mlir.constant(0 : i64) : i64
    %one = llvm.mlir.constant(1 : i64) : i64
    %sa = llvm.mlir.addressof @sink : !llvm.ptr
    llvm.br ^head(%n : i64)
  ^head(%i: i64):
    llvm.store volatile %i, %sa : i64, !llvm.ptr
    %more = llvm.icmp "sgt" %i, %zero : i64
    llvm.cond_br %more, ^step, ^done
  ^step:
    %j = llvm.sub %i, %one : i64
    llvm.br ^head(%j : i64)
  ^done:
    %quiet = llvm.icmp "eq" %crash, %zero : i64
    llvm.cond_br %quiet, ^ok, ^load
  ^load:
    %a = llvm.sub %crash, %crash : i64
    %p = llvm.inttoptr %a : i64 to !llvm.ptr
    %v = llvm.load volatile %p : !llvm.ptr -> i64
    llvm.return %v : i64
  ^ok:
    llvm.return %zero : i64
  }
  llvm.func @main() -> i64 {
    %mode = llvm.mlir.constant(0 : i64) : i64
    %zero = llvm.mlir.constant(0 : i64) : i64
    %one = llvm.mlir.constant(1 : i64) : i64
    %n = llvm.mlir.constant(1000000000 : i64) : i64
    %sa = llvm.mlir.addressof @sink : !llvm.ptr
    %hot = llvm.icmp "eq" %mode, %zero : i64
    llvm.cond_br %hot, ^hot, ^cold
  ^hot:
    %w = llvm.call @Crash_probe(%one) : (i64) -> i64
    %s = llvm.call @Crash_spin(%n, %zero) : (i64, i64) -> i64
    %r = llvm.call @Crash_probe(%s) : (i64) -> i64
    %r1 = llvm.add %r, %w : i64
    llvm.store volatile %r1, %sa : i64, !llvm.ptr
    llvm.return %zero : i64
  ^cold:
    %c = llvm.call @Crash_spin(%n, %one) : (i64, i64) -> i64
    %c1 = llvm.add %c, %one : i64
    llvm.store volatile %c1, %sa : i64, !llvm.ptr
    llvm.return %zero : i64
  }
}
