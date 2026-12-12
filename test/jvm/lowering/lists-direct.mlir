// lists.mlir with a `callee` on every callback template (the compiler's stamp: the closure is that function
// over the op's captures), so the conversion expands each inline with a direct, typed call of the callee
// (EcoToJvmList.cpp) instead of applying the closure: the output must be exactly lists.mlir's (sort_with,
// which keeps ListOps.sortWith, too). test/jvm/dialect/list-direct.mlir checks the SSA form.
// From lists.mlir:
// eco.list.* templates (list.chunks on in the JVM profile): callback order (map first to last, SPAN_014),
// folds, short-circuits, sharing, the native sortWith's comparator calls, filter_map regions, project.closure.
// CHECK: m: 1
// CHECK: m: 2
// CHECK: m: 3
// CHECK: m: 4
// CHECK: map: [10,20,30,40]
// CHECK: indexed_map: [1,102,203,304]
// CHECK: p: 1
// CHECK: p: 2
// CHECK: p: 3
// CHECK: p: 4
// CHECK: filter: [2,4]
// CHECK: filter_map: [1,2]
// CHECK: f: 1
// CHECK: f: 2
// CHECK: f: 3
// CHECK: f: 4
// CHECK: foldl: 1234
// CHECK: f: 4
// CHECK: f: 3
// CHECK: f: 2
// CHECK: f: 1
// CHECK: foldr: 4321
// CHECK: p: 1
// CHECK: p: 2
// CHECK: any: True
// CHECK: p: 1
// CHECK: all: False
// CHECK: length: 4
// CHECK: reverse: [4,3,2,1]
// CHECK: take: [1,2]
// CHECK: take_all_same: True
// CHECK: drop: [3,4]
// CHECK: concat: [1,2,3]
// CHECK: map2: [11,22,33]
// CHECK: map3: [3,6,9,12]
// CHECK: c: 3
// CHECK: c: 3
// CHECK: c: 1
// CHECK: sort_with: [1,2,3]
// CHECK: project_closure: 7
// CHECK: map_captured: [8,9,10,11]
"builtin.module"() ({
  "func.func"() <{function_type = (i64) -> i64, sym_name = "logm", sym_visibility = "private"}> ({
  ^bb0(%a0: i64):
    %l = "eco.string_literal"() {value = "m"} : () -> !eco.value
    "eco.dbg"(%l, %a0) {arg_type_ids = array<i64: 4, 0>} : (!eco.value, i64) -> ()
    %c = "arith.constant"() <{value = 10 : i64}> : () -> i64
    %r = "eco.int.mul"(%a0, %c) : (i64, i64) -> i64
    "eco.return"(%r) : (i64) -> ()
  }) : () -> ()
  "func.func"() <{function_type = (i64, i64) -> i64, sym_name = "step", sym_visibility = "private"}> ({
  ^bb0(%a0: i64, %a1: i64):
    %l = "eco.string_literal"() {value = "f"} : () -> !eco.value
    "eco.dbg"(%l, %a0) {arg_type_ids = array<i64: 4, 0>} : (!eco.value, i64) -> ()
    %c = "arith.constant"() <{value = 10 : i64}> : () -> i64
    %m = "eco.int.mul"(%a1, %c) : (i64, i64) -> i64
    %r = "eco.int.add"(%m, %a0) : (i64, i64) -> i64
    "eco.return"(%r) : (i64) -> ()
  }) : () -> ()
  "func.func"() <{function_type = (i64) -> !eco.value, sym_name = "isEven", sym_visibility = "private"}> ({
  ^bb0(%a0: i64):
    %l = "eco.string_literal"() {value = "p"} : () -> !eco.value
    "eco.dbg"(%l, %a0) {arg_type_ids = array<i64: 4, 0>} : (!eco.value, i64) -> ()
    %c2 = "arith.constant"() <{value = 2 : i64}> : () -> i64
    %m = "eco.int.modby"(%c2, %a0) : (i64, i64) -> i64
    %c0 = "arith.constant"() <{value = 0 : i64}> : () -> i64
    %e = "eco.int.eq"(%m, %c0) : (i64, i64) -> i1
    %b = "eco.box"(%e) : (i1) -> !eco.value
    "eco.return"(%b) : (!eco.value) -> ()
  }) : () -> ()
  "func.func"() <{function_type = (i64, i64) -> !eco.value, sym_name = "cmpLog", sym_visibility = "private"}> ({
  ^bb0(%a0: i64, %a1: i64):
    %l = "eco.string_literal"() {value = "c"} : () -> !eco.value
    "eco.dbg"(%l, %a0) {arg_type_ids = array<i64: 4, 0>} : (!eco.value, i64) -> ()
    %r = "eco.int.cmp_order"(%a0, %a1) : (i64, i64) -> !eco.value
    "eco.return"(%r) : (!eco.value) -> ()
  }) : () -> ()
  "func.func"() <{function_type = (i64) -> !eco.value, sym_name = "half", sym_visibility = "private"}> ({
  ^bb0(%a0: i64):
    %c2 = "arith.constant"() <{value = 2 : i64}> : () -> i64
    %m = "eco.int.modby"(%c2, %a0) : (i64, i64) -> i64
    %c0 = "arith.constant"() <{value = 0 : i64}> : () -> i64
    %e = "eco.int.eq"(%m, %c0) : (i64, i64) -> i1
    %r = "eco.case"(%e) ({
      %h = "eco.int.div"(%a0, %c2) : (i64, i64) -> i64
      %j = "eco.construct.custom"(%h) {constructor = "Just", size = 1 : i64, slot_kinds = array<i8: 1>, tag = 0 : i64} : (i64) -> !eco.value
      "eco.yield"(%j) : (!eco.value) -> ()
    }, {
      %n = "eco.constant.null_cons"() {tag = 1 : i64} : () -> !eco.value
      "eco.yield"(%n) : (!eco.value) -> ()
    }) {case_kind = "bool", tags = array<i64: 1, 0>} : (i1) -> !eco.value
    "eco.return"(%r) : (!eco.value) -> ()
  }) : () -> ()
  "func.func"() <{function_type = (i64, i64) -> i64, sym_name = "pairIdx", sym_visibility = "private"}> ({
  ^bb0(%a0: i64, %a1: i64):
    %c = "arith.constant"() <{value = 100 : i64}> : () -> i64
    %m = "eco.int.mul"(%a0, %c) : (i64, i64) -> i64
    %r = "eco.int.add"(%m, %a1) : (i64, i64) -> i64
    "eco.return"(%r) : (i64) -> ()
  }) : () -> ()
  "func.func"() <{function_type = (i64, i64) -> i64, sym_name = "add2", sym_visibility = "private"}> ({
  ^bb0(%a0: i64, %a1: i64):
    %r = "eco.int.add"(%a0, %a1) : (i64, i64) -> i64
    "eco.return"(%r) : (i64) -> ()
  }) : () -> ()
  "func.func"() <{function_type = (i64, i64, i64) -> i64, sym_name = "sum3", sym_visibility = "private"}> ({
  ^bb0(%a0: i64, %a1: i64, %a2: i64):
    %r = "eco.int.add"(%a0, %a1) : (i64, i64) -> i64
    %s = "eco.int.add"(%r, %a2) : (i64, i64) -> i64
    "eco.return"(%s) : (i64) -> ()
  }) : () -> ()
  "func.func"() <{function_type = (i64, i64) -> i64, sym_name = "addk$cap", sym_visibility = "private"}> ({
  ^bb0(%a0: i64, %a1: i64):
    %r = "eco.int.add"(%a0, %a1) : (i64, i64) -> i64
    "eco.return"(%r) : (i64) -> ()
  }) : () -> ()
  "func.func"() <{function_type = () -> (!eco.value), sym_name = "lists_main", sym_visibility = "private"}> ({
    %v1 = "eco.constant"() {kind = 2 : i32} : () -> !eco.value
    %v2 = "arith.constant"() <{value = 4 : i64}> : () -> i64
    %v3 = "eco.construct.list"(%v2, %v1) {head_kind = 1 : i64, head_unboxed = true} : (i64, !eco.value) -> !eco.value
    %v4 = "arith.constant"() <{value = 3 : i64}> : () -> i64
    %v5 = "eco.construct.list"(%v4, %v3) {head_kind = 1 : i64, head_unboxed = true} : (i64, !eco.value) -> !eco.value
    %v6 = "arith.constant"() <{value = 2 : i64}> : () -> i64
    %v7 = "eco.construct.list"(%v6, %v5) {head_kind = 1 : i64, head_unboxed = true} : (i64, !eco.value) -> !eco.value
    %v8 = "arith.constant"() <{value = 1 : i64}> : () -> i64
    %v9 = "eco.construct.list"(%v8, %v7) {head_kind = 1 : i64, head_unboxed = true} : (i64, !eco.value) -> !eco.value
    %v10 = "eco.papCreate"() {arity = 1 : i64, function = @logm, num_captured = 0 : i64} : () -> !eco.value
    %v11 = "eco.list.map"(%v10, %v9) {callee = @logm, in_kinds = array<i64: 1>, result_kind = 1 : i64} : (!eco.value, !eco.value) -> !eco.value
    %v12 = "eco.string_literal"() {value = "map"} : () -> !eco.value
    "eco.dbg"(%v12, %v11) {arg_type_ids = array<i64: 4, 6>} : (!eco.value, !eco.value) -> ()
    %v13 = "eco.papCreate"() {arity = 2 : i64, function = @pairIdx, num_captured = 0 : i64} : () -> !eco.value
    %v14 = "eco.list.indexed_map"(%v13, %v9) {callee = @pairIdx, in_kinds = array<i64: 1>, result_kind = 0 : i64} : (!eco.value, !eco.value) -> !eco.value
    %v15 = "eco.string_literal"() {value = "indexed_map"} : () -> !eco.value
    "eco.dbg"(%v15, %v14) {arg_type_ids = array<i64: 4, 6>} : (!eco.value, !eco.value) -> ()
    %v16 = "eco.papCreate"() {arity = 1 : i64, function = @isEven, num_captured = 0 : i64} : () -> !eco.value
    %v17 = "eco.list.filter"(%v16, %v9) {callee = @isEven, in_kinds = array<i64: 1>, result_kind = 0 : i64} : (!eco.value, !eco.value) -> !eco.value
    %v18 = "eco.string_literal"() {value = "filter"} : () -> !eco.value
    "eco.dbg"(%v18, %v17) {arg_type_ids = array<i64: 4, 6>} : (!eco.value, !eco.value) -> ()
    %v20 = "eco.papCreate"() {arity = 1 : i64, function = @half, num_captured = 0 : i64} : () -> !eco.value
    %v19 = "eco.list.filter_map"(%v20, %v9) ({
    ^bb0(%fa: !eco.value):
      %ft = "eco.get_tag"(%fa) : (!eco.value) -> i32
      %f0 = "arith.constant"() <{value = 0 : i32}> : () -> i32
      %fj = "arith.cmpi"(%ft, %f0) <{predicate = 0 : i64}> : (i32, i32) -> i1
      "eco.list.unwrap_yield"(%fj) : (i1) -> ()
    }, {
    ^bb0(%fb: !eco.value):
      %fp = "eco.project.custom"(%fb) {field_index = 0 : i64} : (!eco.value) -> i64
      "eco.list.unwrap_yield"(%fp) : (i64) -> ()
    }) {callee = @half, in_kinds = array<i64: 1>, result_kind = 1 : i64} : (!eco.value, !eco.value) -> !eco.value
    %v21 = "eco.string_literal"() {value = "filter_map"} : () -> !eco.value
    "eco.dbg"(%v21, %v19) {arg_type_ids = array<i64: 4, 6>} : (!eco.value, !eco.value) -> ()
    %v22 = "eco.papCreate"() {arity = 2 : i64, function = @step, num_captured = 0 : i64} : () -> !eco.value
    %v23 = "arith.constant"() <{value = 0 : i64}> : () -> i64
    %v24 = "eco.list.foldl"(%v22, %v23, %v9) {callee = @step, in_kinds = array<i64: 1>, result_kind = 0 : i64} : (!eco.value, i64, !eco.value) -> i64
    %v25 = "eco.string_literal"() {value = "foldl"} : () -> !eco.value
    "eco.dbg"(%v25, %v24) {arg_type_ids = array<i64: 4, 0>} : (!eco.value, i64) -> ()
    %v26 = "eco.papCreate"() {arity = 2 : i64, function = @step, num_captured = 0 : i64} : () -> !eco.value
    %v27 = "arith.constant"() <{value = 0 : i64}> : () -> i64
    %v28 = "eco.list.foldr"(%v26, %v27, %v9) {callee = @step, in_kinds = array<i64: 1>, result_kind = 0 : i64} : (!eco.value, i64, !eco.value) -> i64
    %v29 = "eco.string_literal"() {value = "foldr"} : () -> !eco.value
    "eco.dbg"(%v29, %v28) {arg_type_ids = array<i64: 4, 0>} : (!eco.value, i64) -> ()
    %v30 = "eco.papCreate"() {arity = 1 : i64, function = @isEven, num_captured = 0 : i64} : () -> !eco.value
    %v31 = "eco.list.any"(%v30, %v9) {callee = @isEven, in_kinds = array<i64: 1>, result_kind = 0 : i64} : (!eco.value, !eco.value) -> !eco.value
    %v32 = "eco.string_literal"() {value = "any"} : () -> !eco.value
    "eco.dbg"(%v32, %v31) {arg_type_ids = array<i64: 4, 3>} : (!eco.value, !eco.value) -> ()
    %v33 = "eco.papCreate"() {arity = 1 : i64, function = @isEven, num_captured = 0 : i64} : () -> !eco.value
    %v34 = "eco.list.all"(%v33, %v9) {callee = @isEven, in_kinds = array<i64: 1>, result_kind = 0 : i64} : (!eco.value, !eco.value) -> !eco.value
    %v35 = "eco.string_literal"() {value = "all"} : () -> !eco.value
    "eco.dbg"(%v35, %v34) {arg_type_ids = array<i64: 4, 3>} : (!eco.value, !eco.value) -> ()
    %v36 = "eco.list.length"(%v9) : (!eco.value) -> i64
    %v37 = "eco.string_literal"() {value = "length"} : () -> !eco.value
    "eco.dbg"(%v37, %v36) {arg_type_ids = array<i64: 4, 0>} : (!eco.value, i64) -> ()
    %v38 = "eco.list.reverse"(%v9) {kind = 1 : i64} : (!eco.value) -> !eco.value
    %v39 = "eco.string_literal"() {value = "reverse"} : () -> !eco.value
    "eco.dbg"(%v39, %v38) {arg_type_ids = array<i64: 4, 6>} : (!eco.value, !eco.value) -> ()
    %v40 = "arith.constant"() <{value = 2 : i64}> : () -> i64
    %v41 = "eco.list.take"(%v40, %v9) {kind = 1 : i64} : (i64, !eco.value) -> !eco.value
    %v42 = "eco.string_literal"() {value = "take"} : () -> !eco.value
    "eco.dbg"(%v42, %v41) {arg_type_ids = array<i64: 4, 6>} : (!eco.value, !eco.value) -> ()
    %v43 = "arith.constant"() <{value = 9 : i64}> : () -> i64
    %v44 = "eco.list.take"(%v43, %v9) {kind = 1 : i64} : (i64, !eco.value) -> !eco.value
    %v45 = "eco.value.eq"(%v44, %v9) : (!eco.value, !eco.value) -> i1
    %v46 = "eco.string_literal"() {value = "take_all_same"} : () -> !eco.value
    "eco.dbg"(%v46, %v45) {arg_type_ids = array<i64: 4, 3>} : (!eco.value, i1) -> ()
    %v47 = "arith.constant"() <{value = 2 : i64}> : () -> i64
    %v48 = "eco.list.drop"(%v47, %v9) {kind = 1 : i64} : (i64, !eco.value) -> !eco.value
    %v49 = "eco.string_literal"() {value = "drop"} : () -> !eco.value
    "eco.dbg"(%v49, %v48) {arg_type_ids = array<i64: 4, 6>} : (!eco.value, !eco.value) -> ()
    %v50 = "eco.constant"() {kind = 2 : i32} : () -> !eco.value
    %v51 = "eco.constant"() {kind = 2 : i32} : () -> !eco.value
    %v52 = "arith.constant"() <{value = 2 : i64}> : () -> i64
    %v53 = "eco.construct.list"(%v52, %v51) {head_kind = 1 : i64, head_unboxed = true} : (i64, !eco.value) -> !eco.value
    %v54 = "arith.constant"() <{value = 1 : i64}> : () -> i64
    %v55 = "eco.construct.list"(%v54, %v53) {head_kind = 1 : i64, head_unboxed = true} : (i64, !eco.value) -> !eco.value
    %v56 = "eco.constant"() {kind = 2 : i32} : () -> !eco.value
    %v57 = "eco.constant"() {kind = 2 : i32} : () -> !eco.value
    %v58 = "arith.constant"() <{value = 3 : i64}> : () -> i64
    %v59 = "eco.construct.list"(%v58, %v57) {head_kind = 1 : i64, head_unboxed = true} : (i64, !eco.value) -> !eco.value
    %v60 = "eco.construct.list"(%v59, %v50) : (!eco.value, !eco.value) -> !eco.value
    %v61 = "eco.construct.list"(%v56, %v60) : (!eco.value, !eco.value) -> !eco.value
    %v62 = "eco.construct.list"(%v55, %v61) : (!eco.value, !eco.value) -> !eco.value
    %v63 = "eco.list.concat"(%v62) {kind = 1 : i64} : (!eco.value) -> !eco.value
    %v64 = "eco.string_literal"() {value = "concat"} : () -> !eco.value
    "eco.dbg"(%v64, %v63) {arg_type_ids = array<i64: 4, 6>} : (!eco.value, !eco.value) -> ()
    %v65 = "eco.papCreate"() {arity = 2 : i64, function = @add2, num_captured = 0 : i64} : () -> !eco.value
    %v66 = "eco.constant"() {kind = 2 : i32} : () -> !eco.value
    %v67 = "arith.constant"() <{value = 30 : i64}> : () -> i64
    %v68 = "eco.construct.list"(%v67, %v66) {head_kind = 1 : i64, head_unboxed = true} : (i64, !eco.value) -> !eco.value
    %v69 = "arith.constant"() <{value = 20 : i64}> : () -> i64
    %v70 = "eco.construct.list"(%v69, %v68) {head_kind = 1 : i64, head_unboxed = true} : (i64, !eco.value) -> !eco.value
    %v71 = "arith.constant"() <{value = 10 : i64}> : () -> i64
    %v72 = "eco.construct.list"(%v71, %v70) {head_kind = 1 : i64, head_unboxed = true} : (i64, !eco.value) -> !eco.value
    %v73 = "eco.list.map2"(%v65, %v9, %v72) {callee = @add2, in_kinds = array<i64: 1, 1>, result_kind = 1 : i64} : (!eco.value, !eco.value, !eco.value) -> !eco.value
    %v74 = "eco.string_literal"() {value = "map2"} : () -> !eco.value
    "eco.dbg"(%v74, %v73) {arg_type_ids = array<i64: 4, 6>} : (!eco.value, !eco.value) -> ()
    %v75 = "eco.papCreate"() {arity = 3 : i64, function = @sum3, num_captured = 0 : i64} : () -> !eco.value
    %v76 = "eco.list.map3"(%v75, %v9, %v9, %v9) {callee = @sum3, in_kinds = array<i64: 1, 1, 1>, result_kind = 1 : i64} : (!eco.value, !eco.value, !eco.value, !eco.value) -> !eco.value
    %v77 = "eco.string_literal"() {value = "map3"} : () -> !eco.value
    "eco.dbg"(%v77, %v76) {arg_type_ids = array<i64: 4, 6>} : (!eco.value, !eco.value) -> ()
    %v78 = "eco.papCreate"() {arity = 2 : i64, function = @cmpLog, num_captured = 0 : i64} : () -> !eco.value
    %v79 = "eco.constant"() {kind = 2 : i32} : () -> !eco.value
    %v80 = "arith.constant"() <{value = 2 : i64}> : () -> i64
    %v81 = "eco.construct.list"(%v80, %v79) {head_kind = 1 : i64, head_unboxed = true} : (i64, !eco.value) -> !eco.value
    %v82 = "arith.constant"() <{value = 1 : i64}> : () -> i64
    %v83 = "eco.construct.list"(%v82, %v81) {head_kind = 1 : i64, head_unboxed = true} : (i64, !eco.value) -> !eco.value
    %v84 = "arith.constant"() <{value = 3 : i64}> : () -> i64
    %v85 = "eco.construct.list"(%v84, %v83) {head_kind = 1 : i64, head_unboxed = true} : (i64, !eco.value) -> !eco.value
    %v86 = "eco.list.sort_with"(%v78, %v85) {callee = @cmpLog, in_kinds = array<i64: 1, 1>, result_kind = 0 : i64} : (!eco.value, !eco.value) -> !eco.value
    %v87 = "eco.string_literal"() {value = "sort_with"} : () -> !eco.value
    "eco.dbg"(%v87, %v86) {arg_type_ids = array<i64: 4, 6>} : (!eco.value, !eco.value) -> ()
    %v88 = "arith.constant"() <{value = 7 : i64}> : () -> i64
    %v89 = "eco.papCreate"(%v88) {arity = 2 : i64, function = @addk$cap, num_captured = 1 : i64, slot_kinds = array<i8: 1>} : (i64) -> !eco.value
    %v90 = "eco.project.closure"(%v89) {index = 0 : i64, is_unboxed = true} : (!eco.value) -> i64
    %v91 = "eco.string_literal"() {value = "project_closure"} : () -> !eco.value
    "eco.dbg"(%v91, %v90) {arg_type_ids = array<i64: 4, 0>} : (!eco.value, i64) -> ()
    %v92 = "eco.list.map"(%v89, %v9, %v90) {callee = @addk$cap, in_kinds = array<i64: 1>, result_kind = 1 : i64} : (!eco.value, !eco.value, i64) -> !eco.value
    %v93 = "eco.string_literal"() {value = "map_captured"} : () -> !eco.value
    "eco.dbg"(%v93, %v92) {arg_type_ids = array<i64: 4, 6>} : (!eco.value, !eco.value) -> ()
    %v94 = "eco.constant"() {kind = 2 : i32} : () -> !eco.value
    "eco.return"(%v94) : (!eco.value) -> ()
  }) : () -> ()
  "func.func"() <{function_type = () -> (!eco.value), sym_name = "main", sym_visibility = "private"}> ({
    %v1 = "eco.call"() {callee = @lists_main} : () -> !eco.value
    "eco.return"(%v1) : (!eco.value) -> ()
  }) : () -> ()
  "eco.type_table"() {types = [[0, 0, 0], [1, 0, 1], [2, 0, 2], [3, 0, 3], [4, 0, 4], [5, 0, 5], [6, 1, 0], [7, 2, 2, 0, 2], [8, 3, 2, 2], [9, 4, 0, 3], [10, 4, 3, 2], [11, 1, 4]], fields = [[0, 0], [1, 4], [2, 0], [3, 1], [4, 0]], ctors = [[0, 5, 0, 0], [1, 6, 0, 0], [2, 7, 0, 0], [0, 8, 4, 1], [1, 9, 0, 0]], func_args = [], strings = ["field0", "field1", "x", "y", "field0", "LT", "EQ", "GT", "Just", "Nothing"]} : () -> ()
}) : () -> ()
