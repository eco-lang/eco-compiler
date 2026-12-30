// RUN: not %ecoc %s -emit=mlir 2>&1 | %FileCheck %s
//
// CGEN_114: each kind carries exactly its own attributes; a List has an `elem`, never a `prim`.
//
// CHECK: error: 'eco.type_desc' op 'prim' is not used by kind 1

module {
  eco.type_desc @__eco_type_0000000000001_0000000000001 <{key = array<i64: 1, 1>, shape = 1 : i64, kind = 0 : i32, prim = 0 : i32}>
  eco.type_desc @__eco_type_0000000000002_0000000000001 <{key = array<i64: 2, 1>, shape = 2 : i64, kind = 1 : i32, prim = 0 : i32, elem = @__eco_type_0000000000001_0000000000001}>
}
