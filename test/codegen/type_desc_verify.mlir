// RUN: %ecoc %s -emit=mlir 2>&1 | %FileCheck %s
//
// eco.type_desc (CGEN_114) of every kind, and the ops that name descriptors by symbol: eco.type_id, eco.dbg's
// arg_types, eco.value.eq's discardable type and @main's eco.flags_type. The module parses, verifies (each symbol is
// the name of its key, each kind carries exactly its attributes, every reference names a descriptor) and prints
// back. The errors are in type_desc_verify_*.mlir; the conversion to the table form in type_desc_to_table*.mlir.
//
// CHECK: eco.type_desc @__eco_type_0000000000001_0000000000001 <key = [1, 1], shape = 101, kind = 0, prim = 0>
// CHECK: eco.type_desc @__eco_type_0000000000004_0000000000001 <key = [4, 1], shape = 104, kind = 1, elem = @__eco_type_0000000000001_0000000000001>
// CHECK: eco.type_desc @__eco_type_0000000000005_0000000000001 <key = [5, 1], shape = 105, kind = 4, type_name = "Main.Tree", ctors = [[0, "Leaf", 0, []], [1, "Node", 0, [["field0", @__eco_type_0000000000005_0000000000001], ["field1", @__eco_type_0000000000001_0000000000001], ["field2", @__eco_type_0000000000005_0000000000001]]]]>
// CHECK: kind = 8, type_name = "Maybe.Maybe", builtin = 1, type_args = [@__eco_type_0000000000001_0000000000001], field = @__eco_type_0000000000001_0000000000001, null_name = "Nothing", value_name = "Just", null_word = 0>
// CHECK: kind = 9, type_name = "Main.Shape", ctors = [[0, "Circle", 1, [["field0", @__eco_type_0000000000002_0000000000001]]]
// CHECK: kind = 3, fields = [["x", @__eco_type_0000000000002_0000000000001], ["a", @__eco_type_0000000000003_0000000000001]], name_order = [1, 0]>
// CHECK: kind = 5, args = [@__eco_type_0000000000001_0000000000001, @__eco_type_0000000000003_0000000000001], ret = @__eco_type_0000000000001_0000000000001>
// CHECK: kind = 2, elems = [@__eco_type_0000000000001_0000000000001, @__eco_type_0000000000003_0000000000001]>
// CHECK: kind = 6, constraint = 1>
// CHECK: kind = 7, type_name = "Main.Id", ctors = [[0, "Id", 0, [["field0", @__eco_type_0000000000001_0000000000001]]]]>
// CHECK: kind = 4, type_name = "Main.Box", flags = 1, type_args = [@__eco_type_0000000000001_0000000000001], ctors = [[0, "Box", 0, [["field0", @__eco_type_0000000000001_0000000000001]]]]>
// CHECK-LABEL: func.func @main
// CHECK-SAME: eco.flags_type = @__eco_type_000000000000d_0000000000001
// CHECK: eco.type_id @__eco_type_0000000000005_0000000000001 : i64
// CHECK: eco.dbg {{.*}} <arg_types = [@__eco_type_0000000000003_0000000000001, @__eco_type_0000000000001_0000000000001]>
// CHECK: eco.value.eq {{.*}} {type = @__eco_type_0000000000003_0000000000001}

module {
  eco.type_desc @__eco_type_0000000000001_0000000000001 <{key = array<i64: 1, 1>, shape = 101 : i64, kind = 0 : i32, prim = 0 : i32}>
  eco.type_desc @__eco_type_0000000000002_0000000000001 <{key = array<i64: 2, 1>, shape = 102 : i64, kind = 0 : i32, prim = 1 : i32}>
  eco.type_desc @__eco_type_0000000000003_0000000000001 <{key = array<i64: 3, 1>, shape = 103 : i64, kind = 0 : i32, prim = 4 : i32}>
  eco.type_desc @__eco_type_0000000000004_0000000000001 <{key = array<i64: 4, 1>, shape = 104 : i64, kind = 1 : i32, elem = @__eco_type_0000000000001_0000000000001}>
  eco.type_desc @__eco_type_0000000000005_0000000000001 <{key = array<i64: 5, 1>, shape = 105 : i64, kind = 4 : i32, type_name = "Main.Tree",
      ctors = [[0, "Leaf", 0, []], [1, "Node", 0, [["field0", @__eco_type_0000000000005_0000000000001], ["field1", @__eco_type_0000000000001_0000000000001], ["field2", @__eco_type_0000000000005_0000000000001]]]]}>
  eco.type_desc @__eco_type_0000000000006_0000000000001 <{key = array<i64: 6, 1>, shape = 106 : i64, kind = 8 : i32, type_name = "Maybe.Maybe", builtin = 1 : i32,
      type_args = [@__eco_type_0000000000001_0000000000001], field = @__eco_type_0000000000001_0000000000001, null_name = "Nothing", value_name = "Just", null_word = 0 : i32}>
  eco.type_desc @__eco_type_0000000000007_0000000000001 <{key = array<i64: 7, 1>, shape = 107 : i64, kind = 9 : i32, type_name = "Main.Shape",
      ctors = [[0, "Circle", 1, [["field0", @__eco_type_0000000000002_0000000000001]]], [1, "Square", 0, [["field0", @__eco_type_0000000000002_0000000000001], ["field1", @__eco_type_0000000000002_0000000000001]]]]}>
  eco.type_desc @__eco_type_0000000000008_0000000000001 <{key = array<i64: 8, 1>, shape = 108 : i64, kind = 3 : i32,
      fields = [["x", @__eco_type_0000000000002_0000000000001], ["a", @__eco_type_0000000000003_0000000000001]], name_order = array<i32: 1, 0>}>
  eco.type_desc @__eco_type_0000000000009_0000000000001 <{key = array<i64: 9, 1>, shape = 109 : i64, kind = 5 : i32,
      args = [@__eco_type_0000000000001_0000000000001, @__eco_type_0000000000003_0000000000001], ret = @__eco_type_0000000000001_0000000000001}>
  eco.type_desc @__eco_type_000000000000a_0000000000001 <{key = array<i64: 10, 1>, shape = 110 : i64, kind = 2 : i32,
      elems = [@__eco_type_0000000000001_0000000000001, @__eco_type_0000000000003_0000000000001]}>
  eco.type_desc @__eco_type_000000000000b_0000000000001 <{key = array<i64: 11, 1>, shape = 111 : i64, kind = 6 : i32, constraint = 1 : i32}>
  eco.type_desc @__eco_type_000000000000c_0000000000001 <{key = array<i64: 12, 1>, shape = 112 : i64, kind = 7 : i32, type_name = "Main.Id",
      ctors = [[0, "Id", 0, [["field0", @__eco_type_0000000000001_0000000000001]]]]}>
  eco.type_desc @__eco_type_000000000000d_0000000000001 <{key = array<i64: 13, 1>, shape = 113 : i64, kind = 4 : i32, type_name = "Main.Box", flags = 1 : i32,
      type_args = [@__eco_type_0000000000001_0000000000001], ctors = [[0, "Box", 0, [["field0", @__eco_type_0000000000001_0000000000001]]]]}>
  func.func @main() -> i64 attributes {eco.flags_type = @__eco_type_000000000000d_0000000000001} {
    %t = eco.type_id @__eco_type_0000000000005_0000000000001 : i64
    %s = eco.string_literal "hi" : !eco.value
    eco.dbg %s, %t : !eco.value, i64 <{arg_types = [@__eco_type_0000000000003_0000000000001, @__eco_type_0000000000001_0000000000001]}>
    %e = eco.value.eq %s, %s {type = @__eco_type_0000000000003_0000000000001} : !eco.value
    %z = arith.constant 0 : i64
    return %z : i64
  }
}
