// RUN: %ecoc %s -emit=mlir-llvm 2>&1 | %FileCheck %s
// RUN: env ECO_STRLIT_CACHE=0 %ecoc %s -emit=mlir-llvm 2>&1 | %FileCheck %s --check-prefix=NOCACHE
// RUN: not env ECO_TEST_STRING_NAME_CLASH=1 %ecoc %s -emit=mlir-llvm 2>&1 | %FileCheck %s --check-prefix=CLASH
// RUN: %ecoc %s -emit=jit 2>&1 | %FileCheck %s --check-prefix=OUT
// RUN: env ECO_STRLIT_CACHE=0 %ecoc %s -emit=jit 2>&1 | %FileCheck %s --check-prefix=OUT
//
// String globals are named by content (CGEN_111; plans/incremental-front-end-03-order-free-output.md B7):
// a non-empty literal or string-case pattern lowers to `__eco_str_<h>`, h the 128-bit xxh3 of its UTF-8
// bytes in 32 hex digits, high half first. One global per distinct text in the module, shared by
// literals and patterns, `[n x i8]` for ASCII and `[n x i16]` UTF-16 units otherwise, one
// `__eco_strlit$` slot per global; no counter-numbered global (`__eco_str_<N>`, `__eco_str_case_`). The
// empty text has no global. With ECO_TEST_STRING_NAME_CLASH every text gets one name, and two texts
// under one name are a lowering error, never a probe. The program's output is the same with the literal
// cache on and off.
//
// "a" (two literals and a pattern) shares one global; "héllo" (literal and pattern) is UTF-16; "zz" too.
// CHECK-NOT: __eco_str_case_
// CHECK-DAG: llvm.mlir.global internal constant @__eco_str_a96faf705af16834e6c632b61e964e1f() {{.*}} : !llvm.array<1 x i8>
// CHECK-DAG: llvm.mlir.global internal constant @__eco_str_5c04d7f26e6ecfce2ad2fc5553253f9c() {{.*}} : !llvm.array<5 x i16>
// CHECK-DAG: llvm.mlir.global internal constant @__eco_str_6265b9f5c1a576c0ac2a57b8683099f1() {{.*}} : !llvm.array<2 x i8>
// CHECK-DAG: llvm.mlir.global internal @__eco_strlit$__eco_str_a96faf705af16834e6c632b61e964e1f(0 : i64)
// CHECK-DAG: llvm.mlir.global internal @__eco_strlit$__eco_str_5c04d7f26e6ecfce2ad2fc5553253f9c(0 : i64)
// CHECK-DAG: llvm.mlir.global internal @__eco_strlit$__eco_str_6265b9f5c1a576c0ac2a57b8683099f1(0 : i64)
// CHECK-NOT: llvm.mlir.global {{.*}}@__eco_str_{{[0-9]+}}(
// CHECK-NOT: __eco_str_case_
//
// NOCACHE-NOT: __eco_strlit$
// NOCACHE: llvm.mlir.addressof @__eco_str_a96faf705af16834e6c632b61e964e1f
// NOCACHE-NOT: __eco_strlit$
//
// CLASH: string global hash clash: two texts are named __eco_str_00000000000000000000000000000000 (CGEN_111)
//
// OUT: [eco.dbg] 1
// OUT: [eco.dbg] 2
// OUT: [eco.dbg] 3
// OUT: [eco.dbg] 4
// OUT: [eco.dbg] 5
// OUT: [eco.dbg] 3

module {
  // Which pattern `s` matched: 1 "a", 2 "", 3 "héllo", 4 "zz", 5 none.
  func.func @pick(%s: !eco.value) -> i64 {
    %result = eco.case %s : !eco.value [0, 1, 2, 3, 4] -> (i64) {case_kind = "str", string_patterns = ["a", "", "h\C3\A9llo", "zz"]} {
      %r = arith.constant 1 : i64
      eco.yield %r : i64
    }, {
      %r = arith.constant 2 : i64
      eco.yield %r : i64
    }, {
      %r = arith.constant 3 : i64
      eco.yield %r : i64
    }, {
      %r = arith.constant 4 : i64
      eco.yield %r : i64
    }, {
      %r = arith.constant 5 : i64
      eco.yield %r : i64
    }
    return %result : i64
  }

  func.func @main() -> i64 {
    %ia = eco.string_literal "a" : !eco.value
    %ie = eco.string_literal "" : !eco.value
    %ih = eco.string_literal "h\C3\A9llo" : !eco.value
    %iz = eco.string_literal "zz" : !eco.value
    %iq = eco.string_literal "q" : !eco.value
    %ia2 = eco.string_literal "a" : !eco.value
    %r1 = func.call @pick(%ia) : (!eco.value) -> i64
    eco.dbg %r1 : i64
    %r2 = func.call @pick(%ie) : (!eco.value) -> i64
    eco.dbg %r2 : i64
    %r3 = func.call @pick(%ih) : (!eco.value) -> i64
    eco.dbg %r3 : i64
    %r4 = func.call @pick(%iz) : (!eco.value) -> i64
    eco.dbg %r4 : i64
    %r5 = func.call @pick(%iq) : (!eco.value) -> i64
    eco.dbg %r5 : i64
    %r6 = func.call @pick(%ih) : (!eco.value) -> i64
    eco.dbg %r6 : i64
    %ok = func.call @pick(%ia2) : (!eco.value) -> i64
    %zero = arith.constant 0 : i64
    return %zero : i64
  }
}
