// RUN: %ecoc %s -emit=jit 2>&1 | %FileCheck %s --check-prefix=EXEC
// RUN: %ecoc %s -emit=jit --type-descs=table 2>&1 | %FileCheck %s --check-prefix=EXEC
// RUN: %ecoc %s -emit=llvm 2>&1 | %FileCheck %s
// RUN: %ecoc %s -emit=llvm --type-descs=table 2>&1 | %FileCheck %s --check-prefix=TABLE
//
// The host flags type with type descriptors (CGEN_101, CGEN_110): @main's eco.flags_type names the flags type's
// descriptor, and the registration preamble passes `eco.type_id` of it to registerFlagsType. Natively the id is
// a load of the descriptor's word 0 at run time, written by eco_register_type_descs from __eco_init_globals before
// main runs, and __eco_program_info is version 2, whose flags pointer the embedding reads the id through after
// registering at load time (eco_embed.cpp). Under the table fallback the id is the rank, a constant, and the
// program info is version 1. Both runs see the same id: the rank of key (3, 1), 2.
//
// EXEC: [eco.dbg] 2
//
// CHECK: @__eco_program_info = constant { i32, i32, ptr, ptr } { i32 2, i32 3, ptr @__eco_type_roots, ptr @__eco_type_0000000000003_0000000000001 }
// CHECK-LABEL: define i64 @main()
// CHECK: load i32, ptr @__eco_type_0000000000003_0000000000001, align 8
// CHECK-NEXT: zext i32
// CHECK: @Elm_Kernel_Platform_registerFlagsType, i32 1, i32 0, i64 %
// CHECK-NOT: eco.flags_type
//
// TABLE: @__eco_program_info = constant { ptr, i32, i32 } { ptr @__eco_type_graph, i32 2, i32 0 }
// TABLE: @Elm_Kernel_Platform_registerFlagsType, i32 1, i32 0, i64 2

module {
  eco.type_desc @__eco_type_0000000000003_0000000000001 <{key = array<i64: 3, 1>, shape = 3 : i64, kind = 3 : i32,
      fields = [["a", @__eco_type_0000000000001_0000000000001], ["b", @__eco_type_0000000000002_0000000000001]], name_order = array<i32: 0, 1>}>
  eco.type_desc @__eco_type_0000000000001_0000000000001 <{key = array<i64: 1, 1>, shape = 1 : i64, kind = 0 : i32, prim = 0 : i32}>
  eco.type_desc @__eco_type_0000000000002_0000000000001 <{key = array<i64: 2, 1>, shape = 2 : i64, kind = 0 : i32, prim = 4 : i32}>

  func.func private @Elm_Kernel_Platform_registerFlagsType(i64) -> !eco.value attributes {is_kernel = true}

  func.func @main() -> i64 attributes {eco.flags_type = @__eco_type_0000000000003_0000000000001} {
    %t = eco.type_id @__eco_type_0000000000003_0000000000001 : i64
    %u = "eco.call"(%t) {callee = @Elm_Kernel_Platform_registerFlagsType} : (i64) -> !eco.value
    eco.dbg %t : i64
    %z = arith.constant 0 : i64
    return %z : i64
  }
}
