// RUN: %ecoc %s -emit=jit 2>&1 | %FileCheck %s
// RUN: %ecoc %s -emit=jit --type-descs=table 2>&1 | %FileCheck %s
//
// eco.dbg with arg_types (CGEN_036, CGEN_115) over unboxed operands: an Int (i64), a Float (f64) and a Char (i32)
// are passed raw, their kind (1, 2, 3) or'ed into bits 31:30 of the runtime id loaded from the descriptor, and a
// Bool boxed (kind 0). The typed printer must print each as dbg_unboxed_types.mlir's untyped calls do,
// and the --type-descs=table fallback (the kind packed into a constant) the same.

module {
  eco.type_desc @__eco_type_0000000000001_0000000000001 <{key = array<i64: 1, 1>, shape = 1 : i64, kind = 0 : i32, prim = 0 : i32}>
  eco.type_desc @__eco_type_0000000000002_0000000000001 <{key = array<i64: 2, 1>, shape = 2 : i64, kind = 0 : i32, prim = 1 : i32}>
  eco.type_desc @__eco_type_0000000000003_0000000000001 <{key = array<i64: 3, 1>, shape = 3 : i64, kind = 0 : i32, prim = 2 : i32}>
  eco.type_desc @__eco_type_0000000000004_0000000000001 <{key = array<i64: 4, 1>, shape = 4 : i64, kind = 0 : i32, prim = 3 : i32}>
  eco.type_desc @__eco_type_0000000000005_0000000000001 <{key = array<i64: 5, 1>, shape = 5 : i64, kind = 0 : i32, prim = 4 : i32}>

  func.func @main() -> i64 {
    %int_neg = arith.constant -123 : i64
    "eco.dbg"(%int_neg) {arg_types = [@__eco_type_0000000000001_0000000000001]} : (i64) -> ()
    // CHECK: -123
    %int_max = arith.constant 9223372036854775807 : i64
    "eco.dbg"(%int_max) {arg_types = [@__eco_type_0000000000001_0000000000001]} : (i64) -> ()
    // CHECK: 9223372036854775807

    %float_val = arith.constant 3.14159 : f64
    "eco.dbg"(%float_val) {arg_types = [@__eco_type_0000000000002_0000000000001]} : (f64) -> ()
    // CHECK: 3.14159
    %float_inf = arith.constant 0x7FF0000000000000 : f64
    "eco.dbg"(%float_inf) {arg_types = [@__eco_type_0000000000002_0000000000001]} : (f64) -> ()
    // CHECK: Infinity

    %char_A = arith.constant 65 : i32
    "eco.dbg"(%char_A) {arg_types = [@__eco_type_0000000000003_0000000000001]} : (i32) -> ()
    // CHECK: 'A'
    %char_unicode = arith.constant 945 : i32
    "eco.dbg"(%char_unicode) {arg_types = [@__eco_type_0000000000003_0000000000001]} : (i32) -> ()
    // CHECK: 'α'

    %bool_true = arith.constant true
    %boxed_true = eco.box %bool_true : i1 -> !eco.value
    "eco.dbg"(%boxed_true) {arg_types = [@__eco_type_0000000000004_0000000000001]} : (!eco.value) -> ()
    // CHECK: True

    // Five operands in one call: each is printed on its own line, with its own kind bits.
    %label = eco.string_literal "mixed" : !eco.value
    "eco.dbg"(%label, %int_neg, %float_val, %char_A, %boxed_true) {arg_types = [@__eco_type_0000000000005_0000000000001,
        @__eco_type_0000000000001_0000000000001, @__eco_type_0000000000002_0000000000001,
        @__eco_type_0000000000003_0000000000001, @__eco_type_0000000000004_0000000000001]}
        : (!eco.value, i64, f64, i32, !eco.value) -> ()
    // CHECK: "mixed"
    // CHECK-NEXT: -123
    // CHECK-NEXT: 3.14159
    // CHECK-NEXT: 'A'
    // CHECK-NEXT: True

    %zero = arith.constant 0 : i64
    return %zero : i64
  }
}
