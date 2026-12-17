// Scalar CAF thunks (eco.caf_memo + eco.global __eco_cafs$..., returning i64, f64 or i32): evaluated
// once, then the cached value from a primitive static field guarded by a boolean flag field
// (CGEN_068, JVM_CGEN_006). The Int thunk returns 0, which a "field != 0" test would take for
// "not computed".
// CHECK: computing: 1
// CHECK: int: 0
// CHECK: int: 0
// CHECK: computing: 2
// CHECK: float: 2.5
// CHECK: float: 2.5
// CHECK: computing: 3
// CHECK: char: 'C'
// CHECK: char: 'C'
// MAP: count	eco/program/P0.count	()J	caf=count~caf	cafset=count~cafset
"builtin.module"() ({
  "func.func"() <{function_type = () -> (i64), sym_name = "count", sym_visibility = "private"}> ({
    %v1 = "arith.constant"() <{value = 1 : i64}> : () -> i64
    %v2 = "eco.string_literal"() {value = "computing"} : () -> !eco.value
    "eco.dbg"(%v2, %v1) {arg_type_ids = array<i64: 4, 0>} : (!eco.value, i64) -> ()
    %v3 = "arith.constant"() <{value = 0 : i64}> : () -> i64
    "eco.return"(%v3) : (i64) -> ()
  }) {eco.caf_memo} : () -> ()
  "func.func"() <{function_type = () -> (f64), sym_name = "ratio", sym_visibility = "private"}> ({
    %v1 = "arith.constant"() <{value = 2 : i64}> : () -> i64
    %v2 = "eco.string_literal"() {value = "computing"} : () -> !eco.value
    "eco.dbg"(%v2, %v1) {arg_type_ids = array<i64: 4, 0>} : (!eco.value, i64) -> ()
    %v3 = "arith.constant"() <{value = 2.5 : f64}> : () -> f64
    "eco.return"(%v3) : (f64) -> ()
  }) {eco.caf_memo} : () -> ()
  "func.func"() <{function_type = () -> (i32), sym_name = "letter", sym_visibility = "private"}> ({
    %v1 = "arith.constant"() <{value = 3 : i64}> : () -> i64
    %v2 = "eco.string_literal"() {value = "computing"} : () -> !eco.value
    "eco.dbg"(%v2, %v1) {arg_type_ids = array<i64: 4, 0>} : (!eco.value, i64) -> ()
    %v3 = "arith.constant"() <{value = 67 : i32}> : () -> i32
    "eco.return"(%v3) : (i32) -> ()
  }) {eco.caf_memo} : () -> ()
  "func.func"() <{function_type = () -> (!eco.value), sym_name = "caf_main", sym_visibility = "private"}> ({
    %s1 = "eco.string_literal"() {value = "int"} : () -> !eco.value
    %i1 = "eco.call"() {callee = @count} : () -> i64
    "eco.dbg"(%s1, %i1) {arg_type_ids = array<i64: 4, 0>} : (!eco.value, i64) -> ()
    %i2 = "eco.call"() {callee = @count} : () -> i64
    "eco.dbg"(%s1, %i2) {arg_type_ids = array<i64: 4, 0>} : (!eco.value, i64) -> ()
    %s2 = "eco.string_literal"() {value = "float"} : () -> !eco.value
    %f1 = "eco.call"() {callee = @ratio} : () -> f64
    "eco.dbg"(%s2, %f1) {arg_type_ids = array<i64: 4, 1>} : (!eco.value, f64) -> ()
    %f2 = "eco.call"() {callee = @ratio} : () -> f64
    "eco.dbg"(%s2, %f2) {arg_type_ids = array<i64: 4, 1>} : (!eco.value, f64) -> ()
    %s3 = "eco.string_literal"() {value = "char"} : () -> !eco.value
    %c1 = "eco.call"() {callee = @letter} : () -> i32
    "eco.dbg"(%s3, %c1) {arg_type_ids = array<i64: 4, 2>} : (!eco.value, i32) -> ()
    %c2 = "eco.call"() {callee = @letter} : () -> i32
    "eco.dbg"(%s3, %c2) {arg_type_ids = array<i64: 4, 2>} : (!eco.value, i32) -> ()
    %v7 = "eco.constant"() {kind = 2 : i32} : () -> !eco.value
    "eco.return"(%v7) : (!eco.value) -> ()
  }) : () -> ()
  "func.func"() <{function_type = () -> (!eco.value), sym_name = "main", sym_visibility = "private"}> ({
    %v1 = "eco.call"() {callee = @caf_main} : () -> !eco.value
    "eco.return"(%v1) : (!eco.value) -> ()
  }) : () -> ()
  "eco.global"() <{sym_name = "__eco_cafs$count"}> : () -> ()
  "eco.global"() <{sym_name = "__eco_cafs$ratio"}> : () -> ()
  "eco.global"() <{sym_name = "__eco_cafs$letter"}> : () -> ()
  "eco.type_table"() {types = [[0, 0, 0], [1, 0, 1], [2, 0, 2], [3, 0, 3], [4, 0, 4], [5, 0, 5], [6, 1, 0], [7, 2, 2, 0, 2], [8, 3, 2, 2], [9, 4, 0, 3], [10, 4, 3, 2], [11, 1, 4]], fields = [[0, 0], [1, 4], [2, 0], [3, 1], [4, 0]], ctors = [[0, 5, 0, 0], [1, 6, 0, 0], [2, 7, 0, 0], [0, 8, 4, 1], [1, 9, 0, 0]], func_args = [], strings = ["field0", "field1", "x", "y", "field0", "LT", "EQ", "GT", "Just", "Nothing"]} : () -> ()
}) : () -> ()
