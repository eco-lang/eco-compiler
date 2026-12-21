// RUN: %ecoc %s -emit=mlir-eco 2>&1 | %FileCheck %s --check-prefix=ECO
// RUN: %ecoc %s -emit=jit 2>&1 | %FileCheck %s --check-prefix=EXEC
//
// EcoDensifyTypeIds (CGEN_099, NAME_001), the first pass of every pipeline: with `names.stable` on, the front end
// writes stable type keys (2^32 + a hash) at every type-id site outside eco.type_table, and lists them in the table's
// `type_keys`, one per entry of `types`, ascending. The table's own ids are indices. The pass rewrites each key to
// its index and removes `type_keys`; the sites are eco.dbg's arg_type_ids, a `type_id` attribute (eco.value.eq), an
// arith.constant marked eco.type_key (its marker is removed), and eco.flags_type unless it is 0xFFFFFFFF.
// An unmarked constant that happens to equal a key is left alone. densify_type_ids_unknown_key.mlir has the error.
//
//   index 0: Int, key 4294967296;  index 1: List Int, key 4294967300;  index 2: String, key 9000000000000.
//
// ECO-NOT: type_keys
// ECO-NOT: eco.type_key
// ECO-LABEL: func.func @main
// ECO-SAME: eco.flags_type = 1 : i64
// ECO: arith.constant 2 : i64
// ECO: arith.constant 4294967296 : i64
// ECO: arg_type_ids = [2, 0]
// ECO: eco.value.eq
// ECO-SAME: type_id = 2 : i64
// ECO-LABEL: func.func @noFlags
// ECO-SAME: eco.flags_type = 4294967295 : i64
//
// EXEC: 2
// EXEC: 4294967296
// EXEC: hi
// EXEC-SAME: 7
// EXEC: 1

module {
  eco.type_table <{types = [[0, 0, 0], [1, 1, 0], [2, 0, 4]],
                   fields = [],
                   ctors = [],
                   func_args = [],
                   strings = [],
                   type_keys = array<i64: 4294967296, 4294967300, 9000000000000>}>
  func.func @main() -> i64 attributes {eco.flags_type = 4294967300 : i64} {
    %k = arith.constant {eco.type_key} 9000000000000 : i64
    eco.dbg %k : i64
    %n = arith.constant 4294967296 : i64
    eco.dbg %n : i64
    %s = eco.string_literal "hi" : !eco.value
    %x = arith.constant 7 : i64
    "eco.dbg"(%s, %x) {arg_type_ids = array<i64: 9000000000000, 4294967296>} : (!eco.value, i64) -> ()
    %e = eco.value.eq %s, %s {type_id = 9000000000000 : i64} : !eco.value
    %e64 = arith.extui %e : i1 to i64
    eco.dbg %e64 : i64
    %z = arith.constant 0 : i64
    return %z : i64
  }
  func.func @noFlags() -> i64 attributes {eco.flags_type = 4294967295 : i64} {
    %z = arith.constant 0 : i64
    return %z : i64
  }
}
