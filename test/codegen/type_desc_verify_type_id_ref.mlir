// RUN: not %ecoc %s -emit=mlir 2>&1 | %FileCheck %s
//
// CGEN_114: eco.type_id names an eco.type_desc of the module; nothing else has a runtime type id.
//
// CHECK: error: 'eco.type_id' op desc names undefined type descriptor '__eco_type_0000000000002_0000000000001'

module {
  eco.type_desc @__eco_type_0000000000001_0000000000001 <{key = array<i64: 1, 1>, shape = 1 : i64, kind = 0 : i32, prim = 0 : i32}>
  func.func @main() -> i64 {
    %t = eco.type_id @__eco_type_0000000000002_0000000000001 : i64
    return %t : i64
  }
}
