// The table form of type-desc-payload.mlir: the same program with the eco.type_table its descriptors must give
// (ranks in key order, the front end's layout), and the same output.
// CHECK: tree_id: 4
// CHECK: tuple: (7,"seven")
// CHECK: rec: { a = "hi", x = 1.5 }
// CHECK: tree: Node Leaf 7 Leaf
// CHECK: list: [1,7]
// CHECK: float: 2.5
// CHECK: [eco.dbg] "tree_eq"
// CHECK: [eco.dbg] True
module {
  eco.type_table <{types = [[0, 0, 0], [1, 0, 1], [2, 0, 4], [3, 1, 0], [4, 4, 0, 2], [5, 8, 0, 6, 7, 0, 3, 0], [6, 9, 2, 2], [7, 3, 6, 2], [8, 5, 0, 2, 0], [9, 2, 2, 8, 2], [10, 6, 1], [11, 7, 4, 1], [12, 4, 5, 1]], fields = [[2, 4], [3, 0], [4, 4], [2, 1], [2, 1], [3, 1], [12, 1], [13, 2], [0, 0], [0, 2], [2, 0], [2, 0]], ctors = [[0, 0, 0, 0], [1, 1, 0, 3], [0, 9, 3, 2147483649], [1, 10, 4, 2], [0, 14, 10, 1], [0, 16, 11, 1]], func_args = [0, 2], strings = ["Leaf", "Node", "field0", "field1", "field2", "Main.Tree", "Nothing", "Just", "Maybe.Maybe", "Circle", "Square", "Main.Shape", "x", "a", "Id", "Main.Id", "Box", "Main.Box"], type_meta = [[-1, 0, 0], [-1, 0, 0], [-1, 0, 0], [-1, 0, 0], [5, 0, 0], [8, 1, 0, 0], [11, 0, 0], [-1, 0, 0, 1, 0], [-1, 0, 0], [-1, 0, 0], [-1, 0, 0], [15, 0, 0], [17, 0, 1, 0]]}>
  func.func @main() -> i64 {
    %t = "arith.constant"() <{value = 4 : i64}> : () -> i64
    %l0 = "eco.string_literal"() {value = "tree_id"} : () -> !eco.value
    "eco.dbg"(%l0, %t) {arg_type_ids = array<i64: 2, 0>} : (!eco.value, i64) -> ()
    %n = "arith.constant"() <{value = 7 : i64}> : () -> i64
    %s7 = "eco.string_literal"() {value = "seven"} : () -> !eco.value
    %tup = "eco.construct.tuple2"(%n, %s7) {unboxed_bitmap = 1 : i64} : (i64, !eco.value) -> !eco.value
    %l1 = "eco.string_literal"() {value = "tuple"} : () -> !eco.value
    "eco.dbg"(%l1, %tup) {arg_type_ids = array<i64: 2, 9>} : (!eco.value, !eco.value) -> ()
    %x = "arith.constant"() <{value = 1.5 : f64}> : () -> f64
    %a = "eco.string_literal"() {value = "hi"} : () -> !eco.value
    %rec = "eco.construct.record"(%x, %a) {field_count = 2 : i64, slot_kinds = array<i8: 2, 0>} : (f64, !eco.value) -> !eco.value
    %l2 = "eco.string_literal"() {value = "rec"} : () -> !eco.value
    "eco.dbg"(%l2, %rec) {arg_type_ids = array<i64: 2, 7>} : (!eco.value, !eco.value) -> ()
    %leaf = "eco.constant.null_cons"() {tag = 0 : i64} : () -> !eco.value
    %node = "eco.construct.custom"(%leaf, %n, %leaf) {size = 3 : i64, slot_kinds = array<i8: 0, 1, 0>, tag = 1 : i64} : (!eco.value, i64, !eco.value) -> !eco.value
    %l3 = "eco.string_literal"() {value = "tree"} : () -> !eco.value
    "eco.dbg"(%l3, %node) {arg_type_ids = array<i64: 2, 4>} : (!eco.value, !eco.value) -> ()
    %nil = "eco.constant"() {kind = 2 : i32} : () -> !eco.value
    %one = "arith.constant"() <{value = 1 : i64}> : () -> i64
    %c1 = "eco.construct.list"(%n, %nil) {head_kind = 1 : i64, head_unboxed = true} : (i64, !eco.value) -> !eco.value
    %c2 = "eco.construct.list"(%one, %c1) {head_kind = 1 : i64, head_unboxed = true} : (i64, !eco.value) -> !eco.value
    %l4 = "eco.string_literal"() {value = "list"} : () -> !eco.value
    "eco.dbg"(%l4, %c2) {arg_type_ids = array<i64: 2, 3>} : (!eco.value, !eco.value) -> ()
    %f = "arith.constant"() <{value = 2.5 : f64}> : () -> f64
    %l5 = "eco.string_literal"() {value = "float"} : () -> !eco.value
    "eco.dbg"(%l5, %f) {arg_type_ids = array<i64: 2, 1>} : (!eco.value, f64) -> ()
    %e = "eco.value.eq"(%node, %node) {type_id = 4 : i64} : (!eco.value, !eco.value) -> i1
    %eb = "eco.box"(%e) : (i1) -> !eco.value
    %l6 = "eco.string_literal"() {value = "tree_eq"} : () -> !eco.value
    "eco.dbg"(%l6, %eb) : (!eco.value, !eco.value) -> ()
    %z = "arith.constant"() <{value = 0 : i64}> : () -> i64
    "func.return"(%z) : (i64) -> ()
  }
  func.func @withFlags() -> i64 attributes {eco.flags_type = 12 : i64} {
    %z = "arith.constant"() <{value = 0 : i64}> : () -> i64
    "func.return"(%z) : (i64) -> ()
  }
}
