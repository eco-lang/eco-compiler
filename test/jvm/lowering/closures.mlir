// Closures (D5): papCreate, papExtend under/exact/over-saturated, self-captures, papCreateGroup,
// capture kinds, kernels as values, interned capture-free closures.
// CHECK: exact: 42
// CHECK: partial: 15
// CHECK: partial_again: 16
// CHECK: interned: True
// CHECK: oversaturated: 3004
// CHECK: captured: 7008
// CHECK: selfcap: 3628800
// CHECK: even10: 1
// CHECK: odd7: 1
// CHECK: odd4: 0
// CHECK: captures_kinds: "v=66.5"
// CHECK: five_args: 123456
// CHECK: float_result: 2.5
// CHECK: char_result: 'z'
// CHECK: kernel_value: 5
// CHECK: kernel_capture: "abcd"
"builtin.module"() ({
  "func.func"() <{function_type = (i64, i64) -> i64, sym_name = "add", sym_visibility = "private"}> ({
  ^bb0(%a: i64, %b: i64):
    %r = "eco.int.add"(%a, %b) : (i64, i64) -> i64
    "eco.return"(%r) : (i64) -> ()
  }) : () -> ()
  "func.func"() <{function_type = (i64, i64) -> i64, sym_name = "adder$cap", sym_visibility = "private"}> ({
  ^bb0(%x: i64, %y: i64):
    %c = "arith.constant"() <{value = 1000 : i64}> : () -> i64
    %m = "eco.int.mul"(%x, %c) : (i64, i64) -> i64
    %r = "eco.int.add"(%m, %y) : (i64, i64) -> i64
    "eco.return"(%r) : (i64) -> ()
  }) : () -> ()
  "func.func"() <{function_type = (i64) -> !eco.value, sym_name = "mkAdder", sym_visibility = "private"}> ({
  ^bb0(%x: i64):
    %c = "eco.papCreate"(%x) {arity = 2 : i64, function = @adder$cap, num_captured = 1 : i64, slot_kinds = array<i8: 1>} : (i64) -> !eco.value
    "eco.return"(%c) : (!eco.value) -> ()
  }) : () -> ()
  "func.func"() <{function_type = (!eco.value, i64) -> i64, sym_name = "fact$cap", sym_visibility = "private"}> ({
  ^bb0(%self: !eco.value, %n: i64):
    %c1 = "arith.constant"() <{value = 1 : i64}> : () -> i64
    %le = "eco.int.le"(%n, %c1) : (i64, i64) -> i1
    %r = "eco.case"(%le) ({
      "eco.yield"(%c1) : (i64) -> ()
    }, {
      %m = "eco.int.sub"(%n, %c1) : (i64, i64) -> i64
      %f = "eco.papExtend"(%self, %m) {remaining_arity = 1 : i64, slot_kinds = array<i8: 1>} : (!eco.value, i64) -> i64
      %p = "eco.int.mul"(%n, %f) : (i64, i64) -> i64
      "eco.yield"(%p) : (i64) -> ()
    }) {case_kind = "bool", tags = array<i64: 1, 0>} : (i1) -> i64
    "eco.return"(%r) : (i64) -> ()
  }) : () -> ()
  "func.func"() <{function_type = (!eco.value, i64) -> i64, sym_name = "isEven$cap", sym_visibility = "private"}> ({
  ^bb0(%odd: !eco.value, %n: i64):
    %c0 = "arith.constant"() <{value = 0 : i64}> : () -> i64
    %eq = "eco.int.eq"(%n, %c0) : (i64, i64) -> i1
    %r = "eco.case"(%eq) ({
      %one = "arith.constant"() <{value = 1 : i64}> : () -> i64
      "eco.yield"(%one) : (i64) -> ()
    }, {
      %c1 = "arith.constant"() <{value = 1 : i64}> : () -> i64
      %m = "eco.int.sub"(%n, %c1) : (i64, i64) -> i64
      %o = "eco.papExtend"(%odd, %m) {slot_kinds = array<i8: 1>} : (!eco.value, i64) -> i64
      "eco.yield"(%o) : (i64) -> ()
    }) {case_kind = "bool", tags = array<i64: 1, 0>} : (i1) -> i64
    "eco.return"(%r) : (i64) -> ()
  }) : () -> ()
  "func.func"() <{function_type = (!eco.value, i64) -> i64, sym_name = "isOdd$cap", sym_visibility = "private"}> ({
  ^bb0(%even: !eco.value, %n: i64):
    %c0 = "arith.constant"() <{value = 0 : i64}> : () -> i64
    %eq = "eco.int.eq"(%n, %c0) : (i64, i64) -> i1
    %r = "eco.case"(%eq) ({
      "eco.yield"(%c0) : (i64) -> ()
    }, {
      %c1 = "arith.constant"() <{value = 1 : i64}> : () -> i64
      %m = "eco.int.sub"(%n, %c1) : (i64, i64) -> i64
      %e = "eco.papExtend"(%even, %m) {slot_kinds = array<i8: 1>} : (!eco.value, i64) -> i64
      "eco.yield"(%e) : (i64) -> ()
    }) {case_kind = "bool", tags = array<i64: 1, 0>} : (i1) -> i64
    "eco.return"(%r) : (i64) -> ()
  }) : () -> ()
  "func.func"() <{function_type = (f64, i32, !eco.value, i64) -> !eco.value, sym_name = "mix$cap", sym_visibility = "private"}> ({
  ^bb0(%f: f64, %c: i32, %s: !eco.value, %n: i64):
    %ci = "eco.char.toInt"(%c) : (i32) -> i64
    %t = "eco.int.add"(%ci, %n) : (i64, i64) -> i64
    %tf = "eco.int.toFloat"(%t) : (i64) -> f64
    %sum = "eco.float.add"(%f, %tf) : (f64, f64) -> f64
    %str = "eco.string.from_float"(%sum) : (f64) -> !eco.value
    %r = "eco.string.append"(%s, %str) : (!eco.value, !eco.value) -> !eco.value
    "eco.return"(%r) : (!eco.value) -> ()
  }) : () -> ()
  "func.func"() <{function_type = (i64, i64, i64, i64, i64, i64) -> i64, sym_name = "weigh6", sym_visibility = "private"}> ({
  ^bb0(%a: i64, %b: i64, %c: i64, %d: i64, %e: i64, %f: i64):
    %c10 = "arith.constant"() <{value = 10 : i64}> : () -> i64
    %r1 = "eco.int.mul"(%a, %c10) : (i64, i64) -> i64
    %r2 = "eco.int.add"(%r1, %b) : (i64, i64) -> i64
    %r3 = "eco.int.mul"(%r2, %c10) : (i64, i64) -> i64
    %r4 = "eco.int.add"(%r3, %c) : (i64, i64) -> i64
    %r5 = "eco.int.mul"(%r4, %c10) : (i64, i64) -> i64
    %r6 = "eco.int.add"(%r5, %d) : (i64, i64) -> i64
    %r7 = "eco.int.mul"(%r6, %c10) : (i64, i64) -> i64
    %r8 = "eco.int.add"(%r7, %e) : (i64, i64) -> i64
    %r9 = "eco.int.mul"(%r8, %c10) : (i64, i64) -> i64
    %r10 = "eco.int.add"(%r9, %f) : (i64, i64) -> i64
    "eco.return"(%r10) : (i64) -> ()
  }) : () -> ()
  "func.func"() <{function_type = (i64) -> f64, sym_name = "half", sym_visibility = "private"}> ({
  ^bb0(%x: i64):
    %f = "eco.int.toFloat"(%x) : (i64) -> f64
    %c = "arith.constant"() <{value = 2.0 : f64}> : () -> f64
    %r = "eco.float.div"(%f, %c) : (f64, f64) -> f64
    "eco.return"(%r) : (f64) -> ()
  }) : () -> ()
  "func.func"() <{function_type = (i64) -> i32, sym_name = "toChar", sym_visibility = "private"}> ({
  ^bb0(%x: i64):
    %r = "eco.char.fromInt"(%x) : (i64) -> i32
    "eco.return"(%r) : (i32) -> ()
  }) : () -> ()
  "func.func"() <{function_type = (!eco.value) -> i64, sym_name = "Elm_Kernel_String_length", sym_visibility = "private"}> ({
  ^bb0(%arg0: !eco.value):
    %0 = "arith.constant"() <{value = 0 : i64}> : () -> i64
    "eco.return"(%0) : (i64) -> ()
  }) {is_kernel = true} : () -> ()
  "func.func"() <{function_type = (!eco.value, !eco.value) -> !eco.value, sym_name = "Elm_Kernel_String_append", sym_visibility = "private"}> ({
  ^bb0(%arg0: !eco.value, %arg1: !eco.value):
    %0 = "eco.constant"() {kind = 2 : i32} : () -> !eco.value
    "eco.return"(%0) : (!eco.value) -> ()
  }) {is_kernel = true} : () -> ()
  "func.func"() <{function_type = () -> (!eco.value), sym_name = "closures_main", sym_visibility = "private"}> ({
    %v1 = "eco.papCreate"() {arity = 2 : i64, function = @add, num_captured = 0 : i64} : () -> !eco.value
    %v2 = "arith.constant"() <{value = 40 : i64}> : () -> i64
    %v3 = "arith.constant"() <{value = 2 : i64}> : () -> i64
    %v4 = "eco.papExtend"(%v1, %v2, %v3) {remaining_arity = 2 : i64, slot_kinds = array<i8: 1, 1>} : (!eco.value, i64, i64) -> i64
    %v5 = "eco.string_literal"() {value = "exact"} : () -> !eco.value
    "eco.dbg"(%v5, %v4) {arg_type_ids = array<i64: 4, 0>} : (!eco.value, i64) -> ()
    %v6 = "arith.constant"() <{value = 10 : i64}> : () -> i64
    %v7 = "eco.papExtend"(%v1, %v6) {remaining_arity = 2 : i64, slot_kinds = array<i8: 1>} : (!eco.value, i64) -> !eco.value
    %v8 = "arith.constant"() <{value = 5 : i64}> : () -> i64
    %v9 = "eco.papExtend"(%v7, %v8) {slot_kinds = array<i8: 1>} : (!eco.value, i64) -> i64
    %v10 = "eco.string_literal"() {value = "partial"} : () -> !eco.value
    "eco.dbg"(%v10, %v9) {arg_type_ids = array<i64: 4, 0>} : (!eco.value, i64) -> ()
    %v11 = "arith.constant"() <{value = 6 : i64}> : () -> i64
    %v12 = "eco.papExtend"(%v7, %v11) {slot_kinds = array<i8: 1>} : (!eco.value, i64) -> i64
    %v13 = "eco.string_literal"() {value = "partial_again"} : () -> !eco.value
    "eco.dbg"(%v13, %v12) {arg_type_ids = array<i64: 4, 0>} : (!eco.value, i64) -> ()
    %v14 = "eco.papCreate"() {arity = 2 : i64, function = @add, num_captured = 0 : i64} : () -> !eco.value
    %v15 = "eco.value.eq"(%v1, %v14) : (!eco.value, !eco.value) -> i1
    %v16 = "eco.string_literal"() {value = "interned"} : () -> !eco.value
    "eco.dbg"(%v16, %v15) {arg_type_ids = array<i64: 4, 3>} : (!eco.value, i1) -> ()
    %v17 = "eco.papCreate"() {arity = 1 : i64, function = @mkAdder, num_captured = 0 : i64} : () -> !eco.value
    %v18 = "arith.constant"() <{value = 3 : i64}> : () -> i64
    %v19 = "arith.constant"() <{value = 4 : i64}> : () -> i64
    %v20 = "eco.papExtend"(%v17, %v18, %v19) {slot_kinds = array<i8: 1, 1>} : (!eco.value, i64, i64) -> i64
    %v21 = "eco.string_literal"() {value = "oversaturated"} : () -> !eco.value
    "eco.dbg"(%v21, %v20) {arg_type_ids = array<i64: 4, 0>} : (!eco.value, i64) -> ()
    %v22 = "arith.constant"() <{value = 7 : i64}> : () -> i64
    %v23 = "eco.call"(%v22) {callee = @mkAdder} : (i64) -> !eco.value
    %v24 = "arith.constant"() <{value = 8 : i64}> : () -> i64
    %v25 = "eco.papExtend"(%v23, %v24) {remaining_arity = 1 : i64, slot_kinds = array<i8: 1>} : (!eco.value, i64) -> i64
    %v26 = "eco.string_literal"() {value = "captured"} : () -> !eco.value
    "eco.dbg"(%v26, %v25) {arg_type_ids = array<i64: 4, 0>} : (!eco.value, i64) -> ()
    %v27 = "eco.constant"() {kind = 2 : i32} : () -> !eco.value
    %v28 = "eco.papCreate"(%v27) {arity = 2 : i64, function = @fact$cap, num_captured = 1 : i64, slot_kinds = array<i8: 0>, self_capture_indices = array<i64: 0>} : (!eco.value) -> !eco.value
    %v29 = "arith.constant"() <{value = 10 : i64}> : () -> i64
    %v30 = "eco.papExtend"(%v28, %v29) {remaining_arity = 1 : i64, slot_kinds = array<i8: 1>} : (!eco.value, i64) -> i64
    %v31 = "eco.string_literal"() {value = "selfcap"} : () -> !eco.value
    "eco.dbg"(%v31, %v30) {arg_type_ids = array<i64: 4, 0>} : (!eco.value, i64) -> ()
    %v32:2 = "eco.papCreateGroup"() {arities = [2, 2], capture_counts = [0, 0], cross_edges = [1, 0, 0, 0, 1, 0], fast_evaluators = [@isEven$cap, @isOdd$cap], functions = [@isEven$cap, @isOdd$cap], num_captured = [1, 1], slot_kinds = [array<i8: 0>, array<i8: 0>]} : () -> (!eco.value, !eco.value)
    %v33 = "arith.constant"() <{value = 10 : i64}> : () -> i64
    %v34 = "eco.papExtend"(%v32#0, %v33) {slot_kinds = array<i8: 1>} : (!eco.value, i64) -> i64
    %v35 = "eco.string_literal"() {value = "even10"} : () -> !eco.value
    "eco.dbg"(%v35, %v34) {arg_type_ids = array<i64: 4, 0>} : (!eco.value, i64) -> ()
    %v36 = "arith.constant"() <{value = 7 : i64}> : () -> i64
    %v37 = "eco.papExtend"(%v32#1, %v36) {slot_kinds = array<i8: 1>} : (!eco.value, i64) -> i64
    %v38 = "eco.string_literal"() {value = "odd7"} : () -> !eco.value
    "eco.dbg"(%v38, %v37) {arg_type_ids = array<i64: 4, 0>} : (!eco.value, i64) -> ()
    %v39 = "arith.constant"() <{value = 4 : i64}> : () -> i64
    %v40 = "eco.papExtend"(%v32#1, %v39) {slot_kinds = array<i8: 1>} : (!eco.value, i64) -> i64
    %v41 = "eco.string_literal"() {value = "odd4"} : () -> !eco.value
    "eco.dbg"(%v41, %v40) {arg_type_ids = array<i64: 4, 0>} : (!eco.value, i64) -> ()
    %v42 = "arith.constant"() <{value = 0.5 : f64}> : () -> f64
    %v43 = "arith.constant"() <{value = 65 : i32}> : () -> i32
    %v44 = "eco.string_literal"() {value = "v="} : () -> !eco.value
    %v45 = "eco.papCreate"(%v42, %v43, %v44) {arity = 4 : i64, function = @mix$cap, num_captured = 3 : i64, slot_kinds = array<i8: 2, 3, 0>} : (f64, i32, !eco.value) -> !eco.value
    %v46 = "arith.constant"() <{value = 1 : i64}> : () -> i64
    %v47 = "eco.papExtend"(%v45, %v46) {remaining_arity = 1 : i64, slot_kinds = array<i8: 1>} : (!eco.value, i64) -> !eco.value
    %v48 = "eco.string_literal"() {value = "captures_kinds"} : () -> !eco.value
    "eco.dbg"(%v48, %v47) {arg_type_ids = array<i64: 4, 4>} : (!eco.value, !eco.value) -> ()
    %v49 = "arith.constant"() <{value = 1 : i64}> : () -> i64
    %v50 = "eco.papCreate"(%v49) {arity = 6 : i64, function = @weigh6, num_captured = 1 : i64, slot_kinds = array<i8: 1>} : (i64) -> !eco.value
    %v51 = "arith.constant"() <{value = 2 : i64}> : () -> i64
    %v52 = "arith.constant"() <{value = 3 : i64}> : () -> i64
    %v53 = "arith.constant"() <{value = 4 : i64}> : () -> i64
    %v54 = "arith.constant"() <{value = 5 : i64}> : () -> i64
    %v55 = "arith.constant"() <{value = 6 : i64}> : () -> i64
    %v56 = "eco.papExtend"(%v50, %v51, %v52, %v53, %v54, %v55) {remaining_arity = 5 : i64, slot_kinds = array<i8: 1, 1, 1, 1, 1>} : (!eco.value, i64, i64, i64, i64, i64) -> i64
    %v57 = "eco.string_literal"() {value = "five_args"} : () -> !eco.value
    "eco.dbg"(%v57, %v56) {arg_type_ids = array<i64: 4, 0>} : (!eco.value, i64) -> ()
    %v58 = "eco.papCreate"() {arity = 1 : i64, function = @half, num_captured = 0 : i64} : () -> !eco.value
    %v59 = "arith.constant"() <{value = 5 : i64}> : () -> i64
    %v60 = "eco.papExtend"(%v58, %v59) {remaining_arity = 1 : i64, slot_kinds = array<i8: 1>} : (!eco.value, i64) -> f64
    %v61 = "eco.string_literal"() {value = "float_result"} : () -> !eco.value
    "eco.dbg"(%v61, %v60) {arg_type_ids = array<i64: 4, 1>} : (!eco.value, f64) -> ()
    %v62 = "eco.papCreate"() {arity = 1 : i64, function = @toChar, num_captured = 0 : i64} : () -> !eco.value
    %v63 = "arith.constant"() <{value = 122 : i64}> : () -> i64
    %v64 = "eco.papExtend"(%v62, %v63) {remaining_arity = 1 : i64, slot_kinds = array<i8: 1>} : (!eco.value, i64) -> i32
    %v65 = "eco.string_literal"() {value = "char_result"} : () -> !eco.value
    "eco.dbg"(%v65, %v64) {arg_type_ids = array<i64: 4, 2>} : (!eco.value, i32) -> ()
    %v66 = "eco.papCreate"() {arity = 1 : i64, function = @Elm_Kernel_String_length, num_captured = 0 : i64} : () -> !eco.value
    %v67 = "eco.string_literal"() {value = "hello"} : () -> !eco.value
    %v68 = "eco.papExtend"(%v66, %v67) {remaining_arity = 1 : i64, slot_kinds = array<i8: 0>} : (!eco.value, !eco.value) -> i64
    %v69 = "eco.string_literal"() {value = "kernel_value"} : () -> !eco.value
    "eco.dbg"(%v69, %v68) {arg_type_ids = array<i64: 4, 0>} : (!eco.value, i64) -> ()
    %v70 = "eco.string_literal"() {value = "ab"} : () -> !eco.value
    %v71 = "eco.papCreate"(%v70) {arity = 2 : i64, function = @Elm_Kernel_String_append, num_captured = 1 : i64, slot_kinds = array<i8: 0>} : (!eco.value) -> !eco.value
    %v72 = "eco.string_literal"() {value = "cd"} : () -> !eco.value
    %v73 = "eco.papExtend"(%v71, %v72) {remaining_arity = 1 : i64, slot_kinds = array<i8: 0>} : (!eco.value, !eco.value) -> !eco.value
    %v74 = "eco.string_literal"() {value = "kernel_capture"} : () -> !eco.value
    "eco.dbg"(%v74, %v73) {arg_type_ids = array<i64: 4, 4>} : (!eco.value, !eco.value) -> ()
    %v75 = "eco.constant"() {kind = 2 : i32} : () -> !eco.value
    "eco.return"(%v75) : (!eco.value) -> ()
  }) : () -> ()
  "func.func"() <{function_type = () -> (!eco.value), sym_name = "main", sym_visibility = "private"}> ({
    %v1 = "eco.call"() {callee = @closures_main} : () -> !eco.value
    "eco.return"(%v1) : (!eco.value) -> ()
  }) : () -> ()
  "eco.type_table"() {types = [[0, 0, 0], [1, 0, 1], [2, 0, 2], [3, 0, 3], [4, 0, 4], [5, 0, 5], [6, 1, 0], [7, 2, 2, 0, 2], [8, 3, 2, 2], [9, 4, 0, 3], [10, 4, 3, 2], [11, 1, 4]], fields = [[0, 0], [1, 4], [2, 0], [3, 1], [4, 0]], ctors = [[0, 5, 0, 0], [1, 6, 0, 0], [2, 7, 0, 0], [0, 8, 4, 1], [1, 9, 0, 0]], func_args = [], strings = ["field0", "field1", "x", "y", "field0", "LT", "EQ", "GT", "Just", "Nothing"]} : () -> ()
}) : () -> ()
