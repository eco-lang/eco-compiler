// CAF thunks (eco.caf_memo + eco.global __eco_caf$...): evaluated once, then the cached value (CGEN_068).
// CHECK: computing: 1
// CHECK: first: (42,"x")
// CHECK: second: (42,"x")
// CHECK: same: True
"builtin.module"() ({
  "func.func"() <{function_type = () -> (!eco.value), sym_name = "answer", sym_visibility = "private"}> ({
    %v1 = "arith.constant"() <{value = 1 : i64}> : () -> i64
    %v2 = "eco.string_literal"() {value = "computing"} : () -> !eco.value
    "eco.dbg"(%v2, %v1) {arg_type_ids = array<i64: 4, 0>} : (!eco.value, i64) -> ()
    %v3 = "arith.constant"() <{value = 42 : i64}> : () -> i64
    %v4 = "eco.box"(%v3) : (i64) -> !eco.value
    %v5 = "eco.string_literal"() {value = "x"} : () -> !eco.value
    %v6 = "eco.construct.tuple2"(%v4, %v5) : (!eco.value, !eco.value) -> !eco.value
    "eco.return"(%v6) : (!eco.value) -> ()
  }) {eco.caf_memo} : () -> ()
  "func.func"() <{function_type = () -> (!eco.value), sym_name = "caf_main", sym_visibility = "private"}> ({
    %v1 = "eco.call"() {callee = @answer} : () -> !eco.value
    %v2 = "eco.call"() {callee = @answer} : () -> !eco.value
    %v3 = "eco.string_literal"() {value = "first"} : () -> !eco.value
    "eco.dbg"(%v3, %v1) {arg_type_ids = array<i64: 4, 7>} : (!eco.value, !eco.value) -> ()
    %v4 = "eco.string_literal"() {value = "second"} : () -> !eco.value
    "eco.dbg"(%v4, %v2) {arg_type_ids = array<i64: 4, 7>} : (!eco.value, !eco.value) -> ()
    %v5 = "eco.value.eq"(%v1, %v2) : (!eco.value, !eco.value) -> i1
    %v6 = "eco.string_literal"() {value = "same"} : () -> !eco.value
    "eco.dbg"(%v6, %v5) {arg_type_ids = array<i64: 4, 3>} : (!eco.value, i1) -> ()
    %v7 = "eco.constant"() {kind = 2 : i32} : () -> !eco.value
    "eco.return"(%v7) : (!eco.value) -> ()
  }) : () -> ()
  "func.func"() <{function_type = () -> (!eco.value), sym_name = "main", sym_visibility = "private"}> ({
    %v1 = "eco.call"() {callee = @caf_main} : () -> !eco.value
    "eco.return"(%v1) : (!eco.value) -> ()
  }) : () -> ()
  "eco.global"() <{sym_name = "__eco_caf$answer"}> : () -> ()
  "eco.type_table"() {types = [[0, 0, 0], [1, 0, 1], [2, 0, 2], [3, 0, 3], [4, 0, 4], [5, 0, 5], [6, 1, 0], [7, 2, 2, 0, 2], [8, 3, 2, 2], [9, 4, 0, 3], [10, 4, 3, 2], [11, 1, 4]], fields = [[0, 0], [1, 4], [2, 0], [3, 1], [4, 0]], ctors = [[0, 5, 0, 0], [1, 6, 0, 0], [2, 7, 0, 0], [0, 8, 4, 1], [1, 9, 0, 0]], func_args = [], strings = ["field0", "field1", "x", "y", "field0", "LT", "EQ", "GT", "Just", "Nothing"]} : () -> ()
}) : () -> ()
