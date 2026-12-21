// RUN: not %ecoc %s -emit=mlir-eco 2>&1 | %FileCheck %s
//
// EcoDensifyTypeIds (CGEN_099) fails loudly on a type-id site it cannot resolve in a module whose type table has
// `type_keys`: a key the table does not list, or a dense id mixed with keys. Left as it is, either would index the
// runtime's type graph out of range. See densify_type_ids.mlir for the rewrite itself.
//
// CHECK-DAG: arith.constant {eco.type_key} value = 4294967297 is not a key of the module's type table
// CHECK-DAG: eco.dbg arg_type_ids entry = 0 is not a type key (below 2^32)

module {
  eco.type_table <{types = [[0, 0, 0]],
                   fields = [],
                   ctors = [],
                   func_args = [],
                   strings = [],
                   type_keys = array<i64: 4294967296>}>
  func.func @main() -> i64 {
    %k = arith.constant {eco.type_key} 4294967297 : i64
    eco.dbg %k : i64
    %x = arith.constant 7 : i64
    "eco.dbg"(%x) {arg_type_ids = array<i64: 0>} : (i64) -> ()
    %z = arith.constant 0 : i64
    return %z : i64
  }
}
