// Type descriptors on the JVM (CGEN_114, JVM_DBG_001, JVM_EQ_002): eco-jvmc first rebuilds the dense type table
// from the module's eco.type_desc ops in key order (eco::lowerTypeDescsToTable) and rewrites eco.type_id, eco.dbg's
// arg_types, eco.value.eq's type and eco.flags_type to the ranks. The descriptors cover every kind (those of
// test/codegen/type_desc_to_table_kinds.mlir, written out of key order); type-desc-payload-table.mlir is the same
// program with the hand-written table they must give, and prints the same lines. The dialect test
// test/jvm/dialect/type-desc-payload.mlir checks that the two type-table payloads are byte-identical.
// CHECK: tree_id: 4
// CHECK: tuple: (7,"seven")
// CHECK: rec: { a = "hi", x = 1.5 }
// CHECK: tree: Node Leaf 7 Leaf
// CHECK: list: [1,7]
// CHECK: float: 2.5
// CHECK: [eco.dbg] "tree_eq"
// CHECK: [eco.dbg] True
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
      type_args = [@__eco_type_0000000000001_0000000000001], field = @__eco_type_0000000000001_0000000000001, null_name = "Nothing", value_name = "Just", null_word = 6 : i32}>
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
    %t = "eco.type_id"() {desc = @__eco_type_0000000000005_0000000000001} : () -> i64
    %l0 = "eco.string_literal"() {value = "tree_id"} : () -> !eco.value
    "eco.dbg"(%l0, %t) {arg_types = [@__eco_type_0000000000003_0000000000001, @__eco_type_0000000000001_0000000000001]} : (!eco.value, i64) -> ()
    %n = "arith.constant"() <{value = 7 : i64}> : () -> i64
    %s7 = "eco.string_literal"() {value = "seven"} : () -> !eco.value
    %tup = "eco.construct.tuple2"(%n, %s7) {unboxed_bitmap = 1 : i64} : (i64, !eco.value) -> !eco.value
    %l1 = "eco.string_literal"() {value = "tuple"} : () -> !eco.value
    "eco.dbg"(%l1, %tup) {arg_types = [@__eco_type_0000000000003_0000000000001, @__eco_type_000000000000a_0000000000001]} : (!eco.value, !eco.value) -> ()
    %x = "arith.constant"() <{value = 1.5 : f64}> : () -> f64
    %a = "eco.string_literal"() {value = "hi"} : () -> !eco.value
    %rec = "eco.construct.record"(%x, %a) {field_count = 2 : i64, slot_kinds = array<i8: 2, 0>} : (f64, !eco.value) -> !eco.value
    %l2 = "eco.string_literal"() {value = "rec"} : () -> !eco.value
    "eco.dbg"(%l2, %rec) {arg_types = [@__eco_type_0000000000003_0000000000001, @__eco_type_0000000000008_0000000000001]} : (!eco.value, !eco.value) -> ()
    %leaf = "eco.constant.null_cons"() {tag = 0 : i64} : () -> !eco.value
    %node = "eco.construct.custom"(%leaf, %n, %leaf) {size = 3 : i64, slot_kinds = array<i8: 0, 1, 0>, tag = 1 : i64} : (!eco.value, i64, !eco.value) -> !eco.value
    %l3 = "eco.string_literal"() {value = "tree"} : () -> !eco.value
    "eco.dbg"(%l3, %node) {arg_types = [@__eco_type_0000000000003_0000000000001, @__eco_type_0000000000005_0000000000001]} : (!eco.value, !eco.value) -> ()
    %nil = "eco.constant"() {kind = 2 : i32} : () -> !eco.value
    %one = "arith.constant"() <{value = 1 : i64}> : () -> i64
    %c1 = "eco.construct.list"(%n, %nil) {head_kind = 1 : i64, head_unboxed = true} : (i64, !eco.value) -> !eco.value
    %c2 = "eco.construct.list"(%one, %c1) {head_kind = 1 : i64, head_unboxed = true} : (i64, !eco.value) -> !eco.value
    %l4 = "eco.string_literal"() {value = "list"} : () -> !eco.value
    "eco.dbg"(%l4, %c2) {arg_types = [@__eco_type_0000000000003_0000000000001, @__eco_type_0000000000004_0000000000001]} : (!eco.value, !eco.value) -> ()
    %f = "arith.constant"() <{value = 2.5 : f64}> : () -> f64
    %l5 = "eco.string_literal"() {value = "float"} : () -> !eco.value
    "eco.dbg"(%l5, %f) {arg_types = [@__eco_type_0000000000003_0000000000001, @__eco_type_0000000000002_0000000000001]} : (!eco.value, f64) -> ()
    %e = "eco.value.eq"(%node, %node) {type = @__eco_type_0000000000005_0000000000001} : (!eco.value, !eco.value) -> i1
    %eb = "eco.box"(%e) : (i1) -> !eco.value
    %l6 = "eco.string_literal"() {value = "tree_eq"} : () -> !eco.value
    "eco.dbg"(%l6, %eb) : (!eco.value, !eco.value) -> ()
    %z = "arith.constant"() <{value = 0 : i64}> : () -> i64
    "func.return"(%z) : (i64) -> ()
  }
  func.func @withFlags() -> i64 attributes {eco.flags_type = @__eco_type_000000000000d_0000000000001} {
    %z = "arith.constant"() <{value = 0 : i64}> : () -> i64
    "func.return"(%z) : (i64) -> ()
  }
}
