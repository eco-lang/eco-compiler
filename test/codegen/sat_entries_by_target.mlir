// RUN: %ecoc %s -emit=mlir-llvm 2>&1 | %FileCheck %s
//
// Which saturated-call entries a function used as a value gets depends on the function alone
// (plans/spooky-relation-cures.md step 24). No call in this program gives a closure it does not know
// any argument, and yet @k gets an entry for 1, 2 and 3 more arguments: if an entry were made only where
// some call needs it, the first such call in one module would change the closures of others.
// - @k has 3 parameters and is given 1 here. That it always has one is a fact of the whole program,
//   so it has an entry for 3 all the same.
// - @f_lambda_0 is a lambda that captures 1 of its 3 parameters, which is a fact of @f, so it has none for 3.
// - @wide has 10 parameters. No call site asks for more than 8.
//
// CHECK-NOT: __closure_sat_f_lambda_0_n3
// CHECK-NOT: __closure_sat_wide_n9
// CHECK-DAG: llvm.func internal @__closure_sat_k_n1_ri
// CHECK-DAG: llvm.func internal @__closure_sat_k_n2_ri
// CHECK-DAG: llvm.func internal @__closure_sat_k_n3_ri
// CHECK-DAG: llvm.func internal @__closure_sat_f_lambda_0_n1_ri
// CHECK-DAG: llvm.func internal @__closure_sat_f_lambda_0_n2_ri
// CHECK-DAG: llvm.func internal @__closure_sat_wide_n1_ri
// CHECK-DAG: llvm.func internal @__closure_sat_wide_n8_ri

module {
  func.func @k(%a: i64, %b: i64, %c: i64) -> i64 {
    eco.return %b : i64
  }
  func.func @f_lambda_0(%a: i64, %b: i64, %c: i64) -> i64 {
    eco.return %c : i64
  }
  func.func @wide(%a: i64, %b: i64, %c: i64, %d: i64, %e: i64, %f: i64, %g: i64, %h: i64, %i: i64, %j: i64) -> i64 {
    eco.return %j : i64
  }
  func.func @f(%x: i64) -> !eco.value {
    %p = "eco.papCreate"(%x) {_result_kind = 1 : i8, slot_kinds = array<i8: 1>, function = @f_lambda_0, arity = 3 : i64, num_captured = 1 : i64} : (i64) -> !eco.value
    eco.return %p : !eco.value
  }
  func.func @useK(%x: i64) -> !eco.value {
    %p = "eco.papCreate"(%x) {_result_kind = 1 : i8, slot_kinds = array<i8: 1>, function = @k, arity = 3 : i64, num_captured = 1 : i64} : (i64) -> !eco.value
    eco.return %p : !eco.value
  }
  func.func @useWide(%x: i64) -> !eco.value {
    %p = "eco.papCreate"(%x) {_result_kind = 1 : i8, slot_kinds = array<i8: 1>, function = @wide, arity = 10 : i64, num_captured = 1 : i64} : (i64) -> !eco.value
    eco.return %p : !eco.value
  }
}
