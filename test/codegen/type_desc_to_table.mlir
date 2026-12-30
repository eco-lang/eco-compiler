// RUN: %ecoc %s -emit=mlir-eco --type-descs=table 2>&1 | %FileCheck %s --check-prefix=ECO
// RUN: %ecoc %s -emit=llvm --type-descs=table 2>&1 | %FileCheck %s
//
// eco::lowerTypeDescsToTable (EcoTypeDescsToTable, the first pass of the pipeline under the --type-descs=table
// fallback; CGEN_114): the descriptors of the three types of type_table_meta_llvm.mlir give exactly its hand-written
// table, so the same globals. The descriptors are written out of key order; the table is in key order.
//
//   key (1, 1): Int.  key (2, 1): "Main.T", builtin Maybe, no constructors, one type argument (Int).
//   key (3, 1): a record of two Ints, heap order a, b, name order 1, 0.
//
// ECO-NOT: eco.type_desc
// ECO: eco.type_table <types = [[0, 0, 0], [1, 4, 0, 0], [2, 3, 0, 2]], fields = [[1, 0], [2, 0]], ctors = [], func_args = [], strings = ["Main.T", "a", "b"], type_meta = [[-1, 0, 0], [0, 1, 0, 0], [-1, 0, 0, 1, 0]]>
//
// The CHECK-DAG lines of type_table_meta_llvm.mlir, and the types blob both give:
// CHECK-DAG: @__eco_type_meta_array = private constant [36 x i8] c"\FF\FF\FF\FF\00\00\00\00\00\00\00\00\00\00\00\00\00\00\00\00\01\00\01\00\FF\FF\FF\FF\01\00\00\00\02\00\00\00"
// CHECK-DAG: @__eco_type_meta_items_array = private constant [12 x i8] c"\00\00\00\00\01\00\00\00\00\00\00\00"
// CHECK-DAG: @__eco_types_array = private constant [60 x i8] c"\00\00\00\00\00\00\00\00\00\00\00\00\00\00\00\00\00\00\00\00\01\00\00\00\04\00\00\00\00\00\00\00\00\00\00\00\00\00\00\00\02\00\00\00\03\00\00\00\00\00\00\00\02\00\00\00\00\00\00\00"
// CHECK-DAG: @__eco_type_graph = constant { ptr, i32, i32, ptr, i32, i32, ptr, i32, i32, ptr, i32, i32, ptr, i32, i32, ptr, i32, i32, ptr, i32, i32 }

module {
  eco.type_desc @__eco_type_0000000000003_0000000000001 <{key = array<i64: 3, 1>, shape = 3 : i64, kind = 3 : i32,
      fields = [["a", @__eco_type_0000000000001_0000000000001], ["b", @__eco_type_0000000000001_0000000000001]], name_order = array<i32: 1, 0>}>
  eco.type_desc @__eco_type_0000000000002_0000000000001 <{key = array<i64: 2, 1>, shape = 2 : i64, kind = 4 : i32, type_name = "Main.T", builtin = 1 : i32,
      type_args = [@__eco_type_0000000000001_0000000000001], ctors = []}>
  eco.type_desc @__eco_type_0000000000001_0000000000001 <{key = array<i64: 1, 1>, shape = 1 : i64, kind = 0 : i32, prim = 0 : i32}>
  func.func @main() -> i64 {
    %z = arith.constant 0 : i64
    return %z : i64
  }
}
