// RUN: %ecoc %s -emit=llvm 2>&1 | %FileCheck %s
//
// eco.type_table lowering (EcoToLLVMGlobals.cpp) of `type_meta` (plans/dynamic.md step 1, CGEN_099): one
// 12-byte EcoTypeMeta per type {u32 name_index, u32 first_item, u16 item_count, u8 builtin, u8 flags}, the
// items of all entries in one u32 array, and both arrays in the root `__eco_type_graph` (TypeInfo.hpp).
//
// Entry 0 = [-1, 0, 0]: Int, no name (0xFFFFFFFF), no items.
// Entry 1 = [0, 1, 0, 0]: "Main.T" (string 0), builtin Maybe (1), no flags, one item: type 0.
// Entry 2 = [-1, 0, 0, 1, 0]: a record, its two slots in field-name order 1, 0 (items 1 and 2).
//
// CHECK-DAG: @__eco_type_meta_array = private constant [36 x i8] c"\FF\FF\FF\FF\00\00\00\00\00\00\00\00\00\00\00\00\00\00\00\00\01\00\01\00\FF\FF\FF\FF\01\00\00\00\02\00\00\00"
// CHECK-DAG: @__eco_type_meta_items_array = private constant [12 x i8] c"\00\00\00\00\01\00\00\00\00\00\00\00"
// CHECK-DAG: @__eco_type_graph = constant { ptr, i32, i32, ptr, i32, i32, ptr, i32, i32, ptr, i32, i32, ptr, i32, i32, ptr, i32, i32, ptr, i32, i32 }

module {
  eco.type_table <{types = [[0, 0, 0], [1, 4, 0, 0], [2, 3, 0, 2]], fields = [[1, 0], [2, 0]], ctors = [], func_args = [], strings = ["Main.T", "a", "b"], type_meta = [[-1, 0, 0], [0, 1, 0, 0], [-1, 0, 0, 1, 0]]}>
  func.func @main() -> i64 {
    %z = arith.constant 0 : i64
    return %z : i64
  }
}
