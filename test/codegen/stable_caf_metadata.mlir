// RUN: %ecoc %s -emit=mlir-llvm 2>&1 | %FileCheck %s
// Frontend ownership must survive eco.global replacement, not be recovered
// from the generated CAF spelling by a backend symbol parser.
module {
  "eco.global"() {
    sym_name = "__eco_caf$stable_fixture",
    eco.unit_id = "eco.unit.v1:fixture",
    eco.symbol_id = "__eco_caf$stable_fixture",
    eco.owner = "fixture.owner",
    eco.module = "Fixture",
    eco.package = "test/identity",
    eco.identity_version = "1"
  } : () -> ()

  func.func @main() -> i64 {
    %zero = arith.constant 0 : i64
    return %zero : i64
  }
}

// CHECK: llvm.mlir.global internal @__eco_caf$stable_fixture
// CHECK-SAME: eco.identity_version = "1"
// CHECK-SAME: eco.module = "Fixture"
// CHECK-SAME: eco.owner = "fixture.owner"
// CHECK-SAME: eco.package = "test/identity"
// CHECK-SAME: eco.symbol_id = "__eco_caf$stable_fixture"
// CHECK-SAME: eco.unit_id = "eco.unit.v1:fixture"
