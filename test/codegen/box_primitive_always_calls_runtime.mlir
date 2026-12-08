// RUN: %ecoc %s -emit=llvm 2>&1 | %FileCheck %s
//
// A box of an Int, Float or Char is always made by a runtime call, never allocated inline and never in an
// allocation group with its neighbours (plans/primitive-boxing-zero.md §5, REP_BOX_002), so that the box
// census and the box assert see every box compiled code makes. Three adjacent boxes and the tuple they fill
// would otherwise be one group.

module {
  func.func @boxes(%i: i64, %f: f64, %c: i32) -> !eco.value {
    %bi = eco.box %i : i64 -> !eco.value
    %bf = eco.box %f : f64 -> !eco.value
    %bc = eco.box %c : i32 -> !eco.value
    %t = eco.construct.tuple3 %bi, %bf, %bc : !eco.value, !eco.value, !eco.value -> !eco.value
    eco.return %t : !eco.value
  }
}

// CHECK-LABEL: define {{.*}}@boxes(
// CHECK: @eco_alloc_int,
// CHECK: @eco_alloc_float,
// CHECK: @eco_alloc_char,
// CHECK-NOT: eco_init_
