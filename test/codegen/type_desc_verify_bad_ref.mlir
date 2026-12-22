// RUN: not %ecoc %s -emit=mlir 2>&1 | %FileCheck %s
//
// CGEN_114: a descriptor refers to other types only by descriptor symbol; a reference to a function (or to nothing)
// is rejected.
//
// CHECK: error: 'eco.type_desc' op field type 'helper' is not an eco.type_desc

module {
  eco.type_desc @__eco_type_0000000000001_0000000000001 <{key = array<i64: 1, 1>, shape = 1 : i64, kind = 0 : i32, prim = 0 : i32}>
  eco.type_desc @__eco_type_0000000000002_0000000000001 <{key = array<i64: 2, 1>, shape = 2 : i64, kind = 3 : i32,
      fields = [["a", @__eco_type_0000000000001_0000000000001], ["b", @helper]], name_order = array<i32: 0, 1>}>
  func.func private @helper() -> i64
}
