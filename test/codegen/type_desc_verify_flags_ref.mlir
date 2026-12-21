// RUN: not %ecoc %s -emit=mlir 2>&1 | %FileCheck %s
//
// CGEN_101, CGEN_109: a symbol-valued eco.flags_type names an eco.type_desc.
//
// CHECK: error: 'func.func' op eco.flags_type 'other' does not name an eco.type_desc

module {
  eco.type_desc @__eco_type_0000000000001_0000000000001 <{key = array<i64: 1, 1>, shape = 1 : i64, kind = 0 : i32, prim = 0 : i32}>
  func.func private @other() -> i64
  func.func @main() -> i64 attributes {eco.flags_type = @other} {
    %z = arith.constant 0 : i64
    return %z : i64
  }
}
