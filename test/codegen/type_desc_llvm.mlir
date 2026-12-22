// RUN: %ecoc %s -emit=llvm 2>&1 | %FileCheck %s
// RUN: %ecoc %s -emit=llvm -opt -exe-reachability 2>&1 | %FileCheck %s --check-prefix=OPT
// RUN: %ecoc %s -emit=llvm --type-descs=table 2>&1 | %FileCheck %s --check-prefix=TABLE
//
// The native lowering of eco.type_desc (CGEN_115). Each descriptor is ONE writable global of its own name: the
// EcoTypeDesc header (TypeDesc.hpp: runtime_id 0xFFFFFFFF, kind, builtin, flags with kDescHasMeta 0x80, version
// 1, the two key lanes, the shape, then name, n, n_items, a, b, items), followed by its own arrays and NUL-terminated
// names, which the header points into with GEPs on the global itself; other types are the addresses of their
// globals. `__eco_type_roots` lists every descriptor in key order, `__eco_init_globals` registers them, and
// `__eco_program_info` is version 2 with @main's flags descriptor.
//
// No function holds a type id as an immediate (FORBID_DBG_002): eco.type_id and each eco.dbg arg_types entry is a
// 32-bit load of word 0 of the descriptor (or'ed with the operand's kind in bits 31:30). The optimized lowering
// keeps the loads. The table fallback (--type-descs=table) is the contrast: there the ranks are constants.
//
// CHECK-DAG: @__eco_type_0000000000001_0000000000001 = global { { i32, i8, i8, i8, i8, i64, i64, i64, ptr, i32, i32, ptr, ptr, ptr } } { { i32, i8, i8, i8, i8, i64, i64, i64, ptr, i32, i32, ptr, ptr, ptr } { i32 -1, i8 0, i8 0, i8 -128, i8 1, i64 1, i64 1, i64 101, ptr null, i32 0, i32 0, ptr null, ptr null, ptr null } }, align 8
// CHECK-DAG: @__eco_type_0000000000005_0000000000001 = global { { i32, i8, i8, i8, i8, i64, i64, i64, ptr, i32, i32, ptr, ptr, ptr }, [2 x { ptr, ptr }], [2 x { i32, i32, ptr, ptr }], [34 x i8] }
// CHECK-SAME: i32 -1, i8 4, i8 0, i8 -128, i8 1, i64 5, i64 1, i64 105, ptr getelementptr inbounds nuw (i8, ptr @__eco_type_0000000000005_0000000000001, i64 176), i32 2, i32 0, ptr getelementptr inbounds nuw (i8, ptr @__eco_type_0000000000005_0000000000001, i64 104), ptr null, ptr null
// CHECK-SAME: ptr getelementptr inbounds nuw (i8, ptr @__eco_type_0000000000005_0000000000001, i64 162), ptr @__eco_type_0000000000005_0000000000001 }, { ptr, ptr } { ptr getelementptr inbounds nuw (i8, ptr @__eco_type_0000000000005_0000000000001, i64 169), ptr @__eco_type_0000000000001_0000000000001 }
// CHECK-SAME: { i32 0, i32 0, ptr getelementptr inbounds nuw (i8, ptr @__eco_type_0000000000005_0000000000001, i64 152), ptr null }, { i32, i32, ptr, ptr } { i32 1, i32 2, ptr getelementptr inbounds nuw (i8, ptr @__eco_type_0000000000005_0000000000001, i64 157), ptr getelementptr inbounds nuw (i8, ptr @__eco_type_0000000000005_0000000000001, i64 72) }
// CHECK-SAME: [34 x i8] c"Leaf\00Node\00field0\00field1\00Main.Tree\00" }, align 8
// CHECK-DAG: [2 x i32] [i32 1, i32 0], [4 x i8] c"x\00a\00" }, align 8
// CHECK-DAG: @__eco_type_roots = constant [4 x ptr] [ptr @__eco_type_0000000000001_0000000000001, ptr @__eco_type_0000000000003_0000000000001, ptr @__eco_type_0000000000005_0000000000001, ptr @__eco_type_0000000000008_0000000000001], align 8
// CHECK-DAG: @__eco_type_root_count = constant i32 4
// CHECK-DAG: @__eco_program_info = constant { i32, i32, ptr, ptr } { i32 2, i32 4, ptr @__eco_type_roots, ptr @__eco_type_0000000000008_0000000000001 }, align 8
// CHECK-LABEL: define i64 @main()
// CHECK: load i32, ptr @__eco_type_0000000000005_0000000000001, align 8
// CHECK-NEXT: zext i32
// CHECK-NEXT: call void @eco_dbg_print_int(i64 %
// CHECK: load i32, ptr @__eco_type_0000000000003_0000000000001, align 8
// CHECK-NEXT: getelementptr [2 x i32]
// CHECK-NEXT: store i32 %
// CHECK: load i32, ptr @__eco_type_0000000000001_0000000000001, align 8
// CHECK-NEXT: or i32 %{{[0-9]+}}, 1073741824
// CHECK-LABEL: define void @__eco_init_globals()
// CHECK-NEXT: load i32, ptr @__eco_type_root_count
// CHECK-NEXT: call void @eco_register_type_descs(ptr @__eco_type_roots, i32 %
// CHECK-NOT: eco.type_desc
// CHECK-NOT: eco_dbg_print_int(i64 {{[0-9]}}
// CHECK-NOT: store i32 {{-?[0-9]}}
// CHECK-NOT: __eco_type_graph
//
// OPT: @__eco_type_0000000000005_0000000000001 = internal global
// OPT-LABEL: define noundef i64 @main()
// OPT: load i32, ptr @__eco_type_0000000000005_0000000000001, align 8
// OPT: tail call void @eco_dbg_print_int(i64 %
// OPT: load i32, ptr @__eco_type_0000000000003_0000000000001, align 8
// OPT: load i32, ptr @__eco_type_0000000000001_0000000000001, align 8
// OPT-NOT: eco_dbg_print_int(i64 {{[0-9]}}
// OPT-NOT: store i32 {{-?[0-9]}}
//
// TABLE: @__eco_type_graph = constant
// TABLE: call void @eco_dbg_print_int(i64 2)
// TABLE: store i32 1073741824
// TABLE-NOT: @__eco_type_roots

module {
  eco.type_desc @__eco_type_0000000000005_0000000000001 <{key = array<i64: 5, 1>, shape = 105 : i64, kind = 4 : i32, type_name = "Main.Tree",
      ctors = [[0, "Leaf", 0, []], [1, "Node", 0, [["field0", @__eco_type_0000000000005_0000000000001], ["field1", @__eco_type_0000000000001_0000000000001]]]]}>
  eco.type_desc @__eco_type_0000000000001_0000000000001 <{key = array<i64: 1, 1>, shape = 101 : i64, kind = 0 : i32, prim = 0 : i32}>
  eco.type_desc @__eco_type_0000000000003_0000000000001 <{key = array<i64: 3, 1>, shape = 103 : i64, kind = 0 : i32, prim = 4 : i32}>
  eco.type_desc @__eco_type_0000000000008_0000000000001 <{key = array<i64: 8, 1>, shape = 108 : i64, kind = 3 : i32,
      fields = [["x", @__eco_type_0000000000001_0000000000001], ["a", @__eco_type_0000000000003_0000000000001]], name_order = array<i32: 1, 0>}>
  func.func @main() -> i64 attributes {eco.flags_type = @__eco_type_0000000000008_0000000000001} {
    %t = eco.type_id @__eco_type_0000000000005_0000000000001 : i64
    eco.dbg %t : i64
    %l = eco.string_literal "n" : !eco.value
    %n = arith.constant 7 : i64
    "eco.dbg"(%l, %n) {arg_types = [@__eco_type_0000000000003_0000000000001, @__eco_type_0000000000001_0000000000001]} : (!eco.value, i64) -> ()
    %z = arith.constant 0 : i64
    return %z : i64
  }
}
