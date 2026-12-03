// RUN: env ECO_STRLIT_CACHE=0 %ecoc %s -emit=mlir-llvm 2>&1 | %FileCheck %s
//
// Stable per-site data identity: duplicate content keeps distinct symbols and
// allocation calls. The companion stable_string_symbols.py checks insertion,
// exact canonical hashes, metadata, deferred initialization and cache slots.

module {
  // EARLIER_OWNER
  func.func @stable_owner() -> !eco.value attributes {
    eco.unit_id = "eco.unit.v1:fixture",
    eco.owner = "fixture.owner",
    eco.module = "Fixture",
    eco.package = "test/identity",
    eco.identity_version = "1"
  } {
    // EARLIER_LITERAL
    %first = eco.string_literal "keep" : !eco.value
    %second = eco.string_literal "keep" : !eco.value
    %unicode = eco.string_literal "\F0\9F\98\80" : !eco.value
    %nul = eco.string_literal "a\00b" : !eco.value
    %invalid = eco.string_literal "\FF" : !eco.value
    %empty = eco.string_literal "" : !eco.value
    eco.dbg %first : !eco.value
    eco.dbg %second : !eco.value
    eco.dbg %unicode : !eco.value
    eco.dbg %nul : !eco.value
    eco.dbg %invalid : !eco.value
    eco.dbg %empty : !eco.value
    return %second : !eco.value
  }

  func.func @stable_case(%s: !eco.value) -> i64 {
    // EARLIER_CASE
    %r = eco.case %s : !eco.value [0, 1, 2, 3, 4] -> (i64)
        {case_kind = "str", string_patterns = ["keep", "keep", "\F0\9F\98\80", ""]} {
      %v = arith.constant 1 : i64
      eco.yield %v : i64
    }, {
      %v = arith.constant 2 : i64
      eco.yield %v : i64
    }, {
      %v = arith.constant 3 : i64
      eco.yield %v : i64
    }, {
      %v = arith.constant 4 : i64
      eco.yield %v : i64
    }, {
      %v = arith.constant 5 : i64
      eco.yield %v : i64
    }
    return %r : i64
  }
}

// CHECK-DAG: llvm.mlir.global internal constant @__eco_str_3ba922608af81ebdb2bec743aa7edc9347e11fa8889c4c849d3512e465e1ba2c
// CHECK-DAG: llvm.mlir.global internal constant @__eco_str_a33d9503988942249dcd49c9c0f35ff4f23be82845095603c01bfd1bf49f0226
// CHECK-DAG: llvm.mlir.global internal constant @__eco_str_308ac647281d43463599893ed10e261cbda104e918931836781d0157f2c7c86e
// CHECK-DAG: llvm.mlir.global internal constant @__eco_str_db21628d5de3342d00a007bc128fda6168271a04ef6fda47f40641144fb5e91c
// CHECK: llvm.func @stable_owner
// CHECK: llvm.call @eco_alloc_string_literal_utf8
// CHECK: llvm.call @eco_alloc_string_literal_utf8
// CHECK: llvm.call @eco_alloc_string_literal
// CHECK: llvm.call @eco_alloc_string_literal_utf8
// CHECK: llvm.call @eco_alloc_string_literal
