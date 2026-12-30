// RUN: env ECO_JIT_UNIT_MAX_OPS=0 %ecoc %s -emit=unit-plan 2>&1 | %FileCheck %s --check-prefix=ONE
// RUN: env ECO_JIT_UNIT_MAX_OPS=1 %ecoc %s -emit=unit-plan 2>&1 | %FileCheck %s --check-prefix=ONE
// RUN: env ECO_JIT_UNIT_MAX_OPS=10 %ecoc %s -emit=unit-plan 2>&1 | %FileCheck %s --check-prefix=SMALL
// RUN: %ecoc %s -emit=unit-plan 2>&1 | %FileCheck %s --check-prefix=ONE
// RUN: env ECO_JIT_UNIT_MAX_OPS=1024 %ecoc %s -emit=unit-plan 2>&1 | %FileCheck %s --check-prefix=BIG
// RUN: not env ECO_JIT_UNIT_MAX_OPS=x %ecoc %s -emit=unit-plan 2>&1 | %FileCheck %s --check-prefix=BAD
//
// The unit size cap (plans/eco-run-jit-05-lazy-engine.md, Design 3 and 13, CGEN_106).
// Without ECO_JIT_UNIT_MAX_OPS, and with 0 and 1, every function is a unit of its own, so that no
// edit moves a function from one unit to another (plans/spooky-relation-cures.md step 23): @f and @g
// have one caller each now, and another module can give them a second. A cap smaller than the
// head keeps the head alone (main has 12 ops, more than 10), while its callees, each within the cap,
// still form units of their own and may take their own certain callees. A cap of 1024 keeps the
// certain callees with main. A value that is not a number fails, naming the variable.
//
// ONE: unit 0 ops {{[0-9]+}}: eco_main
// ONE-NEXT: unit 1 ops {{[0-9]+}}: f
// ONE-NEXT: unit 2 ops {{[0-9]+}}: g
// ONE-NEXT: units: 3
//
// SMALL: unit 0 ops {{[0-9]+}}: eco_main
// SMALL-NEXT: unit 1 ops {{[0-9]+}}: f g
// SMALL-NEXT: units: 2
//
// BIG: unit 0 ops {{[0-9]+}}: eco_main f g
// BIG-NEXT: units: 1
//
// BAD: ECO_JIT_UNIT_MAX_OPS must be a decimal number

module {
  llvm.func @g(%x: i64) -> i64 {
    %one = llvm.mlir.constant(1 : i64) : i64
    %r = llvm.add %x, %one : i64
    llvm.return %r : i64
  }
  llvm.func @f(%x: i64) -> i64 {
    %r = llvm.call @g(%x) : (i64) -> i64
    llvm.return %r : i64
  }
  llvm.func @main() -> i64 {
    %ten = llvm.mlir.constant(10 : i64) : i64
    %a = llvm.call @f(%ten) : (i64) -> i64
    %b = llvm.add %a, %ten : i64
    %c = llvm.mul %b, %ten : i64
    %d = llvm.sub %c, %ten : i64
    %e = llvm.add %d, %ten : i64
    %f = llvm.mul %e, %ten : i64
    %g = llvm.sub %f, %ten : i64
    %h = llvm.add %g, %ten : i64
    llvm.return %h : i64
  }
}
