// RUN: %ecoc %s -emit=mlir-llvm 2>&1 | %FileCheck %s
// RUN: env ECO_MLIR_DROP_CAF_CALLS=0 %ecoc %s -emit=mlir-llvm 2>&1 | %FileCheck %s --check-prefix=OFF
// RUN: %ecoc %s -emit=jit 2>&1 | %FileCheck %s --check-prefix=JIT
//
// EcoFoldProject erases an unused call of a CAF whose body cannot log, crash or loop
// (plans/native-perf-gaps-from-jvm-study.md P5.3), such as the decoder CAF a fused Bytes decoder leaves between
// its reads. A CAF whose body logs (`eco.dbg`, as `Debug.log` would) keeps its call: its output is still printed.
// With `ECO_MLIR_DROP_CAF_CALLS=0` both calls stay.
//
// The test harness reads CHECK-NOT over the whole output (test/CheckPatterns.hpp), and the CAF's own definition
// names it, so the patterns name the call.
// CHECK-LABEL: llvm.func @main
// CHECK-NOT: llvm.call @pure_val
// CHECK: llvm.call @logging_val
// CHECK: llvm.return
//
// OFF-LABEL: llvm.func @main
// OFF: llvm.call @pure_val
// OFF: llvm.return
//
// JIT: 999

module {
  eco.global @__eco_caf$pure_val

  func.func private @pure_val() -> !eco.value attributes { eco.caf_memo } {
    %c = arith.constant 111 : i64
    %v = eco.box %c : i64 -> !eco.value
    eco.return %v : !eco.value
  }

  eco.global @__eco_caf$logging_val

  func.func private @logging_val() -> !eco.value attributes { eco.caf_memo } {
    %marker = arith.constant 999 : i64
    eco.dbg %marker : i64
    %c = arith.constant 222 : i64
    %v = eco.box %c : i64 -> !eco.value
    eco.return %v : !eco.value
  }

  func.func @main() -> i64 {
    %a = "eco.call"() {callee = @pure_val} : () -> !eco.value
    %b = "eco.call"() {callee = @logging_val} : () -> !eco.value
    %z = arith.constant 0 : i64
    return %z : i64
  }
}
