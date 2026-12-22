// eco.value.eq with a descriptor `type` (CGEN_114, JVM_EQ_002): eco-jvmc first rebuilds the dense table from the
// module's eco.type_desc ops in key order (eco::lowerTypeDescsToTable) and rewrites `type` to the rank as `type_id`,
// so the sites lower exactly as value-eq-types.mlir's: the types here have the ranks of that fixture's table
// (6 P = P Float a | Q, 7 Tree = Leaf | Node Tree Int Tree, 8 List Float, 9 { x : Float, s : String },
// 10 Pair Int Bool), a specialised type calls <pkg>Eq.eq$<rank>, a String Rt.stringEq, the recursive Tree and a
// site without a type Rt.valueEq. The second RUN shows the rewritten sites.
//
// RUN: %eco-jvmc %s --emit=jvm-mlir -o - | %FileCheck %s
// RUN: %eco-jvmc %s --emit=eco-mlir -o - | %FileCheck %s --check-prefix=ECO
//
// CHECK-LABEL: jvm.method @sites
// CHECK: jvm.invokestatic @"eco/program/Eq"::@eq$6(
// CHECK: jvm.invokestatic @"eco/runtime/Rt"::@valueEq(
// CHECK: jvm.invokestatic @"eco/program/Eq"::@eq$8(
// CHECK: jvm.invokestatic @"eco/program/Eq"::@eq$9(
// CHECK: jvm.invokestatic @"eco/runtime/Rt"::@stringEq(
// CHECK: jvm.invokestatic @"eco/program/Eq"::@eq$10(
// CHECK: jvm.invokestatic @"eco/runtime/Rt"::@valueEq(
// CHECK-LABEL: jvm.class @"eco/program/Eq"
// CHECK: jvm.method @eq$6
// CHECK-NOT: jvm.method @eq$7
//
// ECO-NOT: eco.type_desc
// ECO: eco.type_table <types = [[0, 0, 0], [1, 0, 1], [2, 0, 2], [3, 0, 3], [4, 0, 4], [5, 6, 0], [6, 4, 0, 2], [7, 4, 2, 2], [8, 1, 1], [9, 3, 5, 2], [10, 4, 4, 1]]
// ECO: {type_id = 6 : i64}
// ECO: {type_id = 7 : i64}
// ECO: {type_id = 8 : i64}
// ECO: {type_id = 9 : i64}
// ECO: {type_id = 4 : i64}
// ECO: {type_id = 10 : i64}
// ECO-NOT: {type = @
module {
  eco.type_desc @__eco_type_0000000000001_0000000000001 <{key = array<i64: 1, 1>, shape = 1 : i64, kind = 0 : i32, prim = 0 : i32}>
  eco.type_desc @__eco_type_0000000000002_0000000000001 <{key = array<i64: 2, 1>, shape = 2 : i64, kind = 0 : i32, prim = 1 : i32}>
  eco.type_desc @__eco_type_0000000000003_0000000000001 <{key = array<i64: 3, 1>, shape = 3 : i64, kind = 0 : i32, prim = 2 : i32}>
  eco.type_desc @__eco_type_0000000000004_0000000000001 <{key = array<i64: 4, 1>, shape = 4 : i64, kind = 0 : i32, prim = 3 : i32}>
  eco.type_desc @__eco_type_0000000000005_0000000000001 <{key = array<i64: 5, 1>, shape = 5 : i64, kind = 0 : i32, prim = 4 : i32}>
  eco.type_desc @__eco_type_0000000000006_0000000000001 <{key = array<i64: 6, 1>, shape = 6 : i64, kind = 6 : i32, constraint = 0 : i32}>
  eco.type_desc @__eco_type_0000000000007_0000000000001 <{key = array<i64: 7, 1>, shape = 7 : i64, kind = 4 : i32, type_name = "Main.P",
      ctors = [[0, "P", 0, [["field0", @__eco_type_0000000000002_0000000000001], ["field1", @__eco_type_0000000000006_0000000000001]]], [1, "Q", 0, []]]}>
  eco.type_desc @__eco_type_0000000000008_0000000000001 <{key = array<i64: 8, 1>, shape = 8 : i64, kind = 4 : i32, type_name = "Main.Tree",
      ctors = [[0, "Leaf", 0, []], [1, "Node", 0, [["field0", @__eco_type_0000000000008_0000000000001], ["field1", @__eco_type_0000000000001_0000000000001], ["field2", @__eco_type_0000000000008_0000000000001]]]]}>
  eco.type_desc @__eco_type_0000000000009_0000000000001 <{key = array<i64: 9, 1>, shape = 9 : i64, kind = 1 : i32, elem = @__eco_type_0000000000002_0000000000001}>
  eco.type_desc @__eco_type_000000000000a_0000000000001 <{key = array<i64: 10, 1>, shape = 10 : i64, kind = 3 : i32,
      fields = [["x", @__eco_type_0000000000002_0000000000001], ["s", @__eco_type_0000000000005_0000000000001]], name_order = array<i32: 1, 0>}>
  eco.type_desc @__eco_type_000000000000b_0000000000001 <{key = array<i64: 11, 1>, shape = 11 : i64, kind = 4 : i32, type_name = "Main.Pair",
      ctors = [[0, "Pair", 0, [["field0", @__eco_type_0000000000001_0000000000001], ["field1", @__eco_type_0000000000004_0000000000001]]]]}>
  func.func @sites(%a: !eco.value, %b: !eco.value) -> i64 {
    %e1 = "eco.value.eq"(%a, %b) {type = @__eco_type_0000000000007_0000000000001} : (!eco.value, !eco.value) -> i1
    %e2 = "eco.value.eq"(%a, %b) {type = @__eco_type_0000000000008_0000000000001} : (!eco.value, !eco.value) -> i1
    %e3 = "eco.value.eq"(%a, %b) {type = @__eco_type_0000000000009_0000000000001} : (!eco.value, !eco.value) -> i1
    %e4 = "eco.value.eq"(%a, %b) {type = @__eco_type_000000000000a_0000000000001} : (!eco.value, !eco.value) -> i1
    %e5 = "eco.value.eq"(%a, %b) {type = @__eco_type_0000000000005_0000000000001} : (!eco.value, !eco.value) -> i1
    %e6 = "eco.value.eq"(%a, %b) {type = @__eco_type_000000000000b_0000000000001} : (!eco.value, !eco.value) -> i1
    %e7 = "eco.value.eq"(%a, %b) : (!eco.value, !eco.value) -> i1
    %b1 = "eco.box"(%e1) : (i1) -> !eco.value
    %b2 = "eco.box"(%e2) : (i1) -> !eco.value
    %b3 = "eco.box"(%e3) : (i1) -> !eco.value
    %b4 = "eco.box"(%e4) : (i1) -> !eco.value
    %b5 = "eco.box"(%e5) : (i1) -> !eco.value
    %b6 = "eco.box"(%e6) : (i1) -> !eco.value
    %b7 = "eco.box"(%e7) : (i1) -> !eco.value
    "eco.dbg"(%b1, %b2, %b3, %b4, %b5, %b6, %b7) : (!eco.value, !eco.value, !eco.value, !eco.value, !eco.value, !eco.value, !eco.value) -> ()
    %z = "arith.constant"() <{value = 0 : i64}> : () -> i64
    "func.return"(%z) : (i64) -> ()
  }
  func.func @main() -> i64 {
    %z = "arith.constant"() <{value = 0 : i64}> : () -> i64
    "func.return"(%z) : (i64) -> ()
  }
}
