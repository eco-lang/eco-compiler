// RUN: %ecoc %s -emit=jit 2>&1 | %FileCheck %s
// RUN: %ecoc %s -emit=jit --type-descs=table 2>&1 | %FileCheck %s
//
// The typed printer (print_typed_value, RuntimeExports.cpp) reading a graph registered from natively lowered type
// descriptors (CGEN_110, HEAP_107): the first line lowers each eco.type_desc to its own global and registers them
// at startup (`eco_register_type_descs`), the second takes the compile-time-ranks fallback (`--type-descs=table`,
// EcoTypeDescsToTable), and both must print the same. The first five checks are those of
// type_table_wrapper_nullable_print.mlir, whose hand-written table these descriptors reproduce; then a recursive
// custom type, a record and a tagged union (HEAP_086), and the runtime ids `eco.type_id` loads, which are the
// ranks in key order (keys (k, 1) below: rank k - 1).
//
//   key 1 Float; 2 Wrapper `Q` over Float (MONO_031); 3 String; 4 Nullable `Maybe String` (Nothing is the spare
//   word of level 1); 5 List of Q; 6 Int; 7 Tree = Leaf | Node Tree Int Tree; 8 { x : Int };
//   9 Tagged T = Boxed Int (tag 3) | Bare { x : Int } (tag 5, bare).

module {
  eco.type_desc @__eco_type_0000000000009_0000000000001 <{key = array<i64: 9, 1>, shape = 9 : i64, kind = 9 : i32, type_name = "Main.T",
      ctors = [[3, "Boxed", 0, [["field0", @__eco_type_0000000000006_0000000000001]]],
               [5, "Bare", 1, [["field0", @__eco_type_0000000000008_0000000000001]]]]}>
  eco.type_desc @__eco_type_0000000000007_0000000000001 <{key = array<i64: 7, 1>, shape = 7 : i64, kind = 4 : i32, type_name = "Main.Tree",
      ctors = [[0, "Leaf", 0, []],
               [1, "Node", 0, [["field0", @__eco_type_0000000000007_0000000000001], ["field1", @__eco_type_0000000000006_0000000000001],
                               ["field2", @__eco_type_0000000000007_0000000000001]]]]}>
  eco.type_desc @__eco_type_0000000000001_0000000000001 <{key = array<i64: 1, 1>, shape = 1 : i64, kind = 0 : i32, prim = 1 : i32}>
  eco.type_desc @__eco_type_0000000000002_0000000000001 <{key = array<i64: 2, 1>, shape = 2 : i64, kind = 7 : i32, type_name = "Main.Q",
      ctors = [[0, "Q", 0, [["field0", @__eco_type_0000000000001_0000000000001]]]]}>
  eco.type_desc @__eco_type_0000000000003_0000000000001 <{key = array<i64: 3, 1>, shape = 3 : i64, kind = 0 : i32, prim = 4 : i32}>
  eco.type_desc @__eco_type_0000000000004_0000000000001 <{key = array<i64: 4, 1>, shape = 4 : i64, kind = 8 : i32, type_name = "Maybe.Maybe",
      type_args = [@__eco_type_0000000000003_0000000000001], field = @__eco_type_0000000000003_0000000000001,
      null_name = "Nothing", value_name = "Just", null_word = 2 : i32}>
  eco.type_desc @__eco_type_0000000000005_0000000000001 <{key = array<i64: 5, 1>, shape = 5 : i64, kind = 1 : i32, elem = @__eco_type_0000000000002_0000000000001}>
  eco.type_desc @__eco_type_0000000000006_0000000000001 <{key = array<i64: 6, 1>, shape = 6 : i64, kind = 0 : i32, prim = 0 : i32}>
  eco.type_desc @__eco_type_0000000000008_0000000000001 <{key = array<i64: 8, 1>, shape = 8 : i64, kind = 3 : i32,
      fields = [["x", @__eco_type_0000000000006_0000000000001]], name_order = array<i32: 0>}>

  func.func @main() -> i64 {
    %f = arith.constant 1.5 : f64
    %bf = eco.box %f : f64 -> !eco.value
    "eco.dbg"(%bf) {arg_types = [@__eco_type_0000000000002_0000000000001]} : (!eco.value) -> ()
    // CHECK: Q 1.5

    %nothing = eco.constant.spare 1 : !eco.value
    "eco.dbg"(%nothing) {arg_types = [@__eco_type_0000000000004_0000000000001]} : (!eco.value) -> ()
    // CHECK: Nothing
    %empty = eco.constant Empty : !eco.value
    "eco.dbg"(%empty) {arg_types = [@__eco_type_0000000000004_0000000000001]} : (!eco.value) -> ()
    // CHECK: Just ""
    %s = eco.string_literal "x" : !eco.value
    "eco.dbg"(%s) {arg_types = [@__eco_type_0000000000004_0000000000001]} : (!eco.value) -> ()
    // CHECK: Just "x"

    %g = arith.constant 2.5 : f64
    %l = eco.construct.list %g, %empty <{head_unboxed = true, head_kind = 2}> : f64, !eco.value -> !eco.value
    "eco.dbg"(%l) {arg_types = [@__eco_type_0000000000005_0000000000001]} : (!eco.value) -> ()
    // CHECK: [Q 2.5]

    // A recursive custom type, through a label and an Int operand (kind bits 31:30 or'ed onto a loaded id).
    %leaf = "eco.constant.null_cons"() {tag = 0 : i64} : () -> !eco.value
    %eight = arith.constant 8 : i64
    %inner = "eco.construct.custom"(%leaf, %eight, %leaf) {size = 3 : i64, slot_kinds = array<i8: 0, 1, 0>, tag = 1 : i64} : (!eco.value, i64, !eco.value) -> !eco.value
    %seven = arith.constant 7 : i64
    %tree = "eco.construct.custom"(%leaf, %seven, %inner) {size = 3 : i64, slot_kinds = array<i8: 0, 1, 0>, tag = 1 : i64} : (!eco.value, i64, !eco.value) -> !eco.value
    %lt = eco.string_literal "tree" : !eco.value
    "eco.dbg"(%lt, %tree) {arg_types = [@__eco_type_0000000000003_0000000000001, @__eco_type_0000000000007_0000000000001]} : (!eco.value, !eco.value) -> ()
    // CHECK: tree: Node Leaf 7 (Node Leaf 8 Leaf)
    %ln = eco.string_literal "n" : !eco.value
    "eco.dbg"(%ln, %seven) {arg_types = [@__eco_type_0000000000003_0000000000001, @__eco_type_0000000000006_0000000000001]} : (!eco.value, i64) -> ()
    // CHECK: n: 7

    // A record.
    %i41 = arith.constant 41 : i64
    %rec = "eco.construct.record"(%i41) {field_count = 1 : i64, slot_kinds = array<i8: 1>} : (i64) -> !eco.value
    "eco.dbg"(%rec) {arg_types = [@__eco_type_0000000000008_0000000000001]} : (!eco.value) -> ()
    // CHECK: { x = 41 }

    // A tagged union: a bare constructor (the record's word tagged 5) and a boxed one (a Custom tagged 3).
    %bare = eco.tag_word %rec [5] : !eco.value -> !eco.value
    "eco.dbg"(%bare) {arg_types = [@__eco_type_0000000000009_0000000000001]} : (!eco.value) -> ()
    // CHECK: Bare { x = 41 }
    %cus = eco.construct.custom(%seven) <{slot_kinds = array<i8: 1>, tag = 3 : i64, size = 1 : i64}> : (i64) -> !eco.value
    %boxed = eco.tag_word %cus [3] : !eco.value -> !eco.value
    "eco.dbg"(%boxed) {arg_types = [@__eco_type_0000000000009_0000000000001]} : (!eco.value) -> ()
    // CHECK: Boxed 7

    // Runtime ids: ranks in key order.
    %tTree = eco.type_id @__eco_type_0000000000007_0000000000001 : i64
    eco.dbg %tTree : i64
    // CHECK: [eco.dbg] 6
    %tT = eco.type_id @__eco_type_0000000000009_0000000000001 : i64
    eco.dbg %tT : i64
    // CHECK: [eco.dbg] 8

    %z = arith.constant 0 : i64
    return %z : i64
  }
}
