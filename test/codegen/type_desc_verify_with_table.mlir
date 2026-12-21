// RUN: not %ecoc %s -emit=mlir 2>&1 | %FileCheck %s
//
// CGEN_035: a module holds an eco.type_table or eco.type_desc ops, never both.
//
// CHECK: error: 'eco.type_table' op a module holds either an eco.type_table or eco.type_desc ops, not both

module {
  eco.type_table <{types = [[0, 0, 0]], fields = [], ctors = [], func_args = [], strings = []}>
  eco.type_desc @__eco_type_0000000000001_0000000000001 <{key = array<i64: 1, 1>, shape = 1 : i64, kind = 0 : i32, prim = 0 : i32}>
}
