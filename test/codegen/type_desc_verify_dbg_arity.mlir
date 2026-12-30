// RUN: not %ecoc %s -emit=mlir 2>&1 | %FileCheck %s
//
// CGEN_036: eco.dbg's arg_types has one descriptor symbol per operand.
//
// CHECK: error: 'eco.dbg' op arg_types has 1 entries for 2 operands

module {
  eco.type_desc @__eco_type_0000000000001_0000000000001 <{key = array<i64: 1, 1>, shape = 1 : i64, kind = 0 : i32, prim = 0 : i32}>
  func.func @main() -> i64 {
    %x = arith.constant 7 : i64
    eco.dbg %x, %x : i64, i64 <{arg_types = [@__eco_type_0000000000001_0000000000001]}>
    return %x : i64
  }
}
