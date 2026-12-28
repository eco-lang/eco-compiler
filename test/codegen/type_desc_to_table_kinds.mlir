// RUN: %ecoc %s -emit=mlir-eco --type-descs=table 2>&1 | %FileCheck %s --check-prefix=ECO
// RUN: %ecoc %s -emit=jit --type-descs=table 2>&1 | %FileCheck %s --check-prefix=EXEC
// RUN: %ecoc %s -emit=jit 2>&1 | %FileCheck %s --check-prefix=EXEC
//
// The last line runs the same module through the native descriptor lowering (CGEN_115), which must print the same.
//
// eco::lowerTypeDescsToTable (CGEN_114; EcoTypeDescsToTable, the --type-descs=table fallback) over every kind, written out of key order, and every use form. The table is
// the front end's layout of the same types in key order (Compiler.GenerateMlir.TypeTable): per type, its fields,
// constructors (each constructor's fields after its name) and function arguments are appended; strings are
// deduplicated in first-use order, a type's own names before its type_name; a bare constructor's field count has
// bit 31 (2147483649 = 1 field, bare); a Nullable's null_word 2054 is spare word 3 (null-cons 0, index 3) of a
// constructor declared first (2048).
//
//   rank 0 Int, 1 Float, 2 String, 3 List Int, 4 Tree = Leaf | Node Tree Int Tree, 5 Maybe Int (Nullable),
//   6 Shape = Circle Float (bare) | Square Float Float (Tagged), 7 { a : String, x : Float } (heap order x, a),
//   8 Int -> String -> Int, 9 ( Int, String ), 10 a type variable, 11 Id Int (Wrapper), 12 Box Int (opaque).
//
// ECO-NOT: eco.type_desc
// ECO: eco.type_table <types = [[0, 0, 0], [1, 0, 1], [2, 0, 4], [3, 1, 0], [4, 4, 0, 2], [5, 8, 0, 6, 7, 0, 3, 1], [6, 9, 2, 2], [7, 3, 6, 2], [8, 5, 0, 2, 0], [9, 2, 2, 8, 2], [10, 6, 1], [11, 7, 4, 1], [12, 4, 5, 1]]
// ECO-SAME: fields = [[2, 4], [3, 0], [4, 4], [2, 1], [2, 1], [3, 1], [12, 1], [13, 2], [0, 0], [0, 2], [2, 0], [2, 0]]
// ECO-SAME: ctors = [[0, 0, 0, 0], [1, 1, 0, 3], [0, 9, 3, 2147483649], [1, 10, 4, 2], [0, 14, 10, 1], [0, 16, 11, 1]]
// ECO-SAME: func_args = [0, 2]
// ECO-SAME: strings = ["Leaf", "Node", "field0", "field1", "field2", "Main.Tree", "Nothing", "Just", "Maybe.Maybe", "Circle", "Square", "Main.Shape", "x", "a", "Id", "Main.Id", "Box", "Main.Box"]
// ECO-SAME: type_meta = [[-1, 0, 0], [-1, 0, 0], [-1, 0, 0], [-1, 0, 0], [5, 0, 0], [8, 1, 0, 0], [11, 0, 0], [-1, 0, 0, 1, 0], [-1, 0, 0], [-1, 0, 0], [-1, 0, 0], [15, 0, 0], [17, 0, 1, 0]]>
// ECO-LABEL: func.func @main
// ECO: arith.constant 4 : i64
// ECO: arg_type_ids = [2, 0]
// ECO: arg_type_ids = [2, 4]
// ECO: arg_type_ids = [2, 7]
// ECO: eco.value.eq {{.*}} {type_id = 4 : i64}
// ECO-NOT: eco.type_id
// ECO-NOT: arg_types
// ECO-LABEL: func.func @withFlags
// ECO-SAME: eco.flags_type = 12 : i64
//
// EXEC: id: 4
// EXEC: tree: Node Leaf 7 Leaf
// EXEC: rec: { a = "hi", x = 1.5 }
// EXEC: eq: 1

module {
  eco.type_desc @__eco_type_000000000000d_0000000000001 <{key = array<i64: 13, 1>, shape = 113 : i64, kind = 4 : i32, type_name = "Main.Box", flags = 1 : i32,
      type_args = [@__eco_type_0000000000001_0000000000001], ctors = [[0, "Box", 0, [["field0", @__eco_type_0000000000001_0000000000001]]]]}>
  eco.type_desc @__eco_type_0000000000008_0000000000001 <{key = array<i64: 8, 1>, shape = 108 : i64, kind = 3 : i32,
      fields = [["x", @__eco_type_0000000000002_0000000000001], ["a", @__eco_type_0000000000003_0000000000001]], name_order = array<i32: 1, 0>}>
  eco.type_desc @__eco_type_0000000000005_0000000000001 <{key = array<i64: 5, 1>, shape = 105 : i64, kind = 4 : i32, type_name = "Main.Tree",
      ctors = [[0, "Leaf", 0, []], [1, "Node", 0, [["field0", @__eco_type_0000000000005_0000000000001], ["field1", @__eco_type_0000000000001_0000000000001], ["field2", @__eco_type_0000000000005_0000000000001]]]]}>
  eco.type_desc @__eco_type_0000000000001_0000000000001 <{key = array<i64: 1, 1>, shape = 101 : i64, kind = 0 : i32, prim = 0 : i32}>
  eco.type_desc @__eco_type_0000000000002_0000000000001 <{key = array<i64: 2, 1>, shape = 102 : i64, kind = 0 : i32, prim = 1 : i32}>
  eco.type_desc @__eco_type_0000000000003_0000000000001 <{key = array<i64: 3, 1>, shape = 103 : i64, kind = 0 : i32, prim = 4 : i32}>
  eco.type_desc @__eco_type_0000000000004_0000000000001 <{key = array<i64: 4, 1>, shape = 104 : i64, kind = 1 : i32, elem = @__eco_type_0000000000001_0000000000001}>
  eco.type_desc @__eco_type_0000000000006_0000000000001 <{key = array<i64: 6, 1>, shape = 106 : i64, kind = 8 : i32, type_name = "Maybe.Maybe", builtin = 1 : i32,
      type_args = [@__eco_type_0000000000001_0000000000001], field = @__eco_type_0000000000001_0000000000001, null_name = "Nothing", value_name = "Just", null_word = 2054 : i32}>
  eco.type_desc @__eco_type_0000000000007_0000000000001 <{key = array<i64: 7, 1>, shape = 107 : i64, kind = 9 : i32, type_name = "Main.Shape",
      ctors = [[0, "Circle", 1, [["field0", @__eco_type_0000000000002_0000000000001]]], [1, "Square", 0, [["field0", @__eco_type_0000000000002_0000000000001], ["field1", @__eco_type_0000000000002_0000000000001]]]]}>
  eco.type_desc @__eco_type_0000000000009_0000000000001 <{key = array<i64: 9, 1>, shape = 109 : i64, kind = 5 : i32,
      args = [@__eco_type_0000000000001_0000000000001, @__eco_type_0000000000003_0000000000001], ret = @__eco_type_0000000000001_0000000000001}>
  eco.type_desc @__eco_type_000000000000a_0000000000001 <{key = array<i64: 10, 1>, shape = 110 : i64, kind = 2 : i32,
      elems = [@__eco_type_0000000000001_0000000000001, @__eco_type_0000000000003_0000000000001]}>
  eco.type_desc @__eco_type_000000000000b_0000000000001 <{key = array<i64: 11, 1>, shape = 111 : i64, kind = 6 : i32, constraint = 1 : i32}>
  eco.type_desc @__eco_type_000000000000c_0000000000001 <{key = array<i64: 12, 1>, shape = 112 : i64, kind = 7 : i32, type_name = "Main.Id",
      ctors = [[0, "Id", 0, [["field0", @__eco_type_0000000000001_0000000000001]]]]}>
  func.func @main() -> i64 {
    %t = eco.type_id @__eco_type_0000000000005_0000000000001 : i64
    %l0 = eco.string_literal "id" : !eco.value
    "eco.dbg"(%l0, %t) {arg_types = [@__eco_type_0000000000003_0000000000001, @__eco_type_0000000000001_0000000000001]} : (!eco.value, i64) -> ()
    %leaf = "eco.constant.null_cons"() {tag = 0 : i64} : () -> !eco.value
    %seven = arith.constant 7 : i64
    %node = "eco.construct.custom"(%leaf, %seven, %leaf) {size = 3 : i64, slot_kinds = array<i8: 0, 1, 0>, tag = 1 : i64} : (!eco.value, i64, !eco.value) -> !eco.value
    %l1 = eco.string_literal "tree" : !eco.value
    "eco.dbg"(%l1, %node) {arg_types = [@__eco_type_0000000000003_0000000000001, @__eco_type_0000000000005_0000000000001]} : (!eco.value, !eco.value) -> ()
    %x = arith.constant 1.5 : f64
    %a = eco.string_literal "hi" : !eco.value
    %rec = "eco.construct.record"(%x, %a) {field_count = 2 : i64, slot_kinds = array<i8: 2, 0>} : (f64, !eco.value) -> !eco.value
    %l2 = eco.string_literal "rec" : !eco.value
    "eco.dbg"(%l2, %rec) {arg_types = [@__eco_type_0000000000003_0000000000001, @__eco_type_0000000000008_0000000000001]} : (!eco.value, !eco.value) -> ()
    %e = eco.value.eq %node, %node {type = @__eco_type_0000000000005_0000000000001} : !eco.value
    %e64 = arith.extui %e : i1 to i64
    %l3 = eco.string_literal "eq" : !eco.value
    "eco.dbg"(%l3, %e64) {arg_types = [@__eco_type_0000000000003_0000000000001, @__eco_type_0000000000001_0000000000001]} : (!eco.value, i64) -> ()
    %z = arith.constant 0 : i64
    return %z : i64
  }
  func.func @withFlags() -> i64 attributes {eco.flags_type = @__eco_type_000000000000d_0000000000001} {
    %z = arith.constant 0 : i64
    return %z : i64
  }
}
