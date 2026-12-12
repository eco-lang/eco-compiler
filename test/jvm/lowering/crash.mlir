// eco.crash: Rt.crash prints the message to stderr and exits with status 1.
// CHECK: before: 1
// CHECK: Elm runtime error: boom
// EXIT: 1
"builtin.module"() ({
  "func.func"() <{function_type = () -> (!eco.value), sym_name = "crash_main", sym_visibility = "private"}> ({
    %v1 = "arith.constant"() <{value = 1 : i64}> : () -> i64
    %v2 = "eco.string_literal"() {value = "before"} : () -> !eco.value
    "eco.dbg"(%v2, %v1) {arg_type_ids = array<i64: 4, 0>} : (!eco.value, i64) -> ()
    %v3 = "eco.string_literal"() {value = "boom"} : () -> !eco.value
    "eco.crash"(%v3) : (!eco.value) -> ()
  }) : () -> ()
  "func.func"() <{function_type = () -> (!eco.value), sym_name = "main", sym_visibility = "private"}> ({
    %v1 = "eco.call"() {callee = @crash_main} : () -> !eco.value
    "eco.return"(%v1) : (!eco.value) -> ()
  }) : () -> ()
  "eco.type_table"() {types = [[0, 0, 0], [1, 0, 1], [2, 0, 2], [3, 0, 3], [4, 0, 4], [5, 0, 5], [6, 1, 0], [7, 2, 2, 0, 2], [8, 3, 2, 2], [9, 4, 0, 3], [10, 4, 3, 2], [11, 1, 4]], fields = [[0, 0], [1, 4], [2, 0], [3, 1], [4, 0]], ctors = [[0, 5, 0, 0], [1, 6, 0, 0], [2, 7, 0, 0], [0, 8, 4, 1], [1, 9, 0, 0]], func_args = [], strings = ["field0", "field1", "x", "y", "field0", "LT", "EQ", "GT", "Just", "Nothing"]} : () -> ()
}) : () -> ()
