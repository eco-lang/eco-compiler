// RUN: env ECO_DUMP_TYPE_GRAPH=stderr %ecoc %s -emit=jit 2>&1 | %FileCheck %s
// RUN: env ECO_DUMP_TYPE_GRAPH=stderr %ecoc %s -emit=jit --type-descs=table 2>&1 | %FileCheck %s
//
// The layout oracle of the native descriptor lowering (CGEN_115, HEAP_109; TypeDesc.hpp has no static tie to the
// emitter): the descriptors of every kind (those of type_desc_to_table_kinds.mlir, written out of key order) are
// lowered to their globals, registered at startup by eco_register_type_descs, which reads them back through the
// EcoTypeDesc structs, and the registered flat graph is dumped (ECO_DUMP_TYPE_GRAPH, TypeGraph.cpp dumpText). The
// fallback (--type-descs=table: EcoTypeDescsToTable, the table lowering, eco_register_type_graph) must dump the
// same text, line for line: the graph from descriptors equals the graph from the table form.
//
// CHECK: eco-type-graph 1
// CHECK-NEXT: counts types=13 fields=12 ctors=6 func_args=2 strings=18 meta=13 meta_items=4
// CHECK-NEXT: t 0 id=0 kind=0 data=000000000000000000000000
// CHECK-NEXT: t 1 id=1 kind=0 data=010000000000000000000000
// CHECK-NEXT: t 2 id=2 kind=0 data=040000000000000000000000
// CHECK-NEXT: t 3 id=3 kind=1 data=000000000000000000000000
// CHECK-NEXT: t 4 id=4 kind=4 data=000000000200000000000000
// CHECK-NEXT: t 5 id=5 kind=8 data=000000000600600007000000
// CHECK-NEXT: t 6 id=6 kind=9 data=020000000200000000000000
// CHECK-NEXT: t 7 id=7 kind=3 data=060000000200000000000000
// CHECK-NEXT: t 8 id=8 kind=5 data=000000000200000000000000
// CHECK-NEXT: t 9 id=9 kind=2 data=020000000800000000000000
// CHECK-NEXT: t 10 id=10 kind=6 data=010000000000000000000000
// CHECK-NEXT: t 11 id=11 kind=7 data=040000000100000000000000
// CHECK-NEXT: t 12 id=12 kind=4 data=050000000100000000000000
// CHECK-NEXT: f 0 name=2 type=4
// CHECK-NEXT: f 1 name=3 type=0
// CHECK-NEXT: f 2 name=4 type=4
// CHECK-NEXT: f 3 name=2 type=1
// CHECK-NEXT: f 4 name=2 type=1
// CHECK-NEXT: f 5 name=3 type=1
// CHECK-NEXT: f 6 name=12 type=1
// CHECK-NEXT: f 7 name=13 type=2
// CHECK-NEXT: f 8 name=0 type=0
// CHECK-NEXT: f 9 name=0 type=2
// CHECK-NEXT: f 10 name=2 type=0
// CHECK-NEXT: f 11 name=2 type=0
// CHECK-NEXT: c 0 tag=0 name=0 first=0 count=0
// CHECK-NEXT: c 1 tag=1 name=1 first=0 count=3
// CHECK-NEXT: c 2 tag=0 name=9 first=3 count=2147483649
// CHECK-NEXT: c 3 tag=1 name=10 first=4 count=2
// CHECK-NEXT: c 4 tag=0 name=14 first=10 count=1
// CHECK-NEXT: c 5 tag=0 name=16 first=11 count=1
// CHECK-NEXT: a 0 type=0
// CHECK-NEXT: a 1 type=2
// CHECK-NEXT: s 0 "Leaf"
// CHECK-NEXT: s 1 "Node"
// CHECK-NEXT: s 2 "field0"
// CHECK-NEXT: s 3 "field1"
// CHECK-NEXT: s 4 "field2"
// CHECK-NEXT: s 5 "Main.Tree"
// CHECK-NEXT: s 6 "Nothing"
// CHECK-NEXT: s 7 "Just"
// CHECK-NEXT: s 8 "Maybe.Maybe"
// CHECK-NEXT: s 9 "Circle"
// CHECK-NEXT: s 10 "Square"
// CHECK-NEXT: s 11 "Main.Shape"
// CHECK-NEXT: s 12 "x"
// CHECK-NEXT: s 13 "a"
// CHECK-NEXT: s 14 "Id"
// CHECK-NEXT: s 15 "Main.Id"
// CHECK-NEXT: s 16 "Box"
// CHECK-NEXT: s 17 "Main.Box"
// CHECK-NEXT: m 0 name=4294967295 first=0 count=0 builtin=0 flags=0
// CHECK-NEXT: m 1 name=4294967295 first=0 count=0 builtin=0 flags=0
// CHECK-NEXT: m 2 name=4294967295 first=0 count=0 builtin=0 flags=0
// CHECK-NEXT: m 3 name=4294967295 first=0 count=0 builtin=0 flags=0
// CHECK-NEXT: m 4 name=5 first=0 count=0 builtin=0 flags=0
// CHECK-NEXT: m 5 name=8 first=0 count=1 builtin=1 flags=0
// CHECK-NEXT: m 6 name=11 first=1 count=0 builtin=0 flags=0
// CHECK-NEXT: m 7 name=4294967295 first=1 count=2 builtin=0 flags=0
// CHECK-NEXT: m 8 name=4294967295 first=3 count=0 builtin=0 flags=0
// CHECK-NEXT: m 9 name=4294967295 first=3 count=0 builtin=0 flags=0
// CHECK-NEXT: m 10 name=4294967295 first=3 count=0 builtin=0 flags=0
// CHECK-NEXT: m 11 name=15 first=3 count=0 builtin=0 flags=0
// CHECK-NEXT: m 12 name=17 first=3 count=1 builtin=0 flags=1
// CHECK-NEXT: i 0 0
// CHECK-NEXT: i 1 1
// CHECK-NEXT: i 2 0
// CHECK-NEXT: i 3 0
// CHECK: main() returned: 0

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
    %z = arith.constant 0 : i64
    return %z : i64
  }
}
