// Heap objects, boxing, strings, lists, aggregates and eco.dbg (D4).
// CHECK: tuple2: (7,"seven")
// CHECK: t2a: 8
// CHECK: t2b: "seven"
// CHECK: t3a: 1.5
// CHECK: t3b: 'x'
// CHECK: t3c: True
// CHECK: record: { x = 3, y = 0.25 }
// CHECK: ry: 0.25
// CHECK: receq: True
// CHECK: list: [1,2,3]
// CHECK: head: 1
// CHECK: tail: [2,3]
// CHECK: append: [1,2,3,2,3]
// CHECK: append_nil: [2,3]
// CHECK: just_field: 9
// CHECK: custeq: True
// CHECK: custne: False
// CHECK: unbox: -5
// CHECK: boxbool: False
// CHECK: unboxbool: True
// CHECK: boxchar: '😀'
// CHECK: const_true: True
// CHECK: sappend: "abcd"
// CHECK: sappend_e: "x"
// CHECK: scmp3: True
// CHECK: sorder: GT
// CHECK: seq_empty: True
// CHECK: literal_unicode: "héllo 😀"
// CHECK: agg_a: 1
// CHECK: to_heap: (1,"one")
// CHECK: 1
// CHECK: "two"
// CHECK: 3.5
"builtin.module"() ({
  "func.func"() <{function_type = () -> (!eco.value), sym_name = "heap_main", sym_visibility = "private"}> ({
    %v1 = "arith.constant"() <{value = 7 : i64}> : () -> i64
    %v2 = "eco.string_literal"() {value = "seven"} : () -> !eco.value
    %v3 = "eco.construct.tuple2"(%v1, %v2) {unboxed_bitmap = 1 : i64} : (i64, !eco.value) -> !eco.value
    %v4 = "eco.string_literal"() {value = "tuple2"} : () -> !eco.value
    "eco.dbg"(%v4, %v3) {arg_type_ids = array<i64: 4, 7>} : (!eco.value, !eco.value) -> ()
    %v5 = "eco.project.tuple2"(%v3) {field = 0 : i64} : (!eco.value) -> i64
    %v6 = "eco.project.tuple2"(%v3) {field = 1 : i64} : (!eco.value) -> !eco.value
    %v7 = "arith.constant"() <{value = 1 : i64}> : () -> i64
    %v8 = "eco.int.add"(%v5, %v7) : (i64, i64) -> i64
    %v9 = "eco.string_literal"() {value = "t2a"} : () -> !eco.value
    "eco.dbg"(%v9, %v8) {arg_type_ids = array<i64: 4, 0>} : (!eco.value, i64) -> ()
    %v10 = "eco.string_literal"() {value = "t2b"} : () -> !eco.value
    "eco.dbg"(%v10, %v6) {arg_type_ids = array<i64: 4, 4>} : (!eco.value, !eco.value) -> ()
    %v11 = "arith.constant"() <{value = true}> : () -> i1
    %v12 = "eco.box"(%v11) : (i1) -> !eco.value
    %v13 = "arith.constant"() <{value = 1.5 : f64}> : () -> f64
    %v14 = "arith.constant"() <{value = 120 : i32}> : () -> i32
    %v15 = "eco.construct.tuple3"(%v13, %v14, %v12) {unboxed_bitmap = 14 : i64} : (f64, i32, !eco.value) -> !eco.value
    %v16 = "eco.project.tuple3"(%v15) {field = 0 : i64} : (!eco.value) -> f64
    %v17 = "eco.string_literal"() {value = "t3a"} : () -> !eco.value
    "eco.dbg"(%v17, %v16) {arg_type_ids = array<i64: 4, 1>} : (!eco.value, f64) -> ()
    %v18 = "eco.project.tuple3"(%v15) {field = 1 : i64} : (!eco.value) -> i32
    %v19 = "eco.string_literal"() {value = "t3b"} : () -> !eco.value
    "eco.dbg"(%v19, %v18) {arg_type_ids = array<i64: 4, 2>} : (!eco.value, i32) -> ()
    %v20 = "eco.project.tuple3"(%v15) {field = 2 : i64} : (!eco.value) -> !eco.value
    %v21 = "eco.string_literal"() {value = "t3c"} : () -> !eco.value
    "eco.dbg"(%v21, %v20) {arg_type_ids = array<i64: 4, 3>} : (!eco.value, !eco.value) -> ()
    %v22 = "arith.constant"() <{value = 3 : i64}> : () -> i64
    %v23 = "arith.constant"() <{value = 0.25 : f64}> : () -> f64
    %v24 = "eco.construct.record"(%v22, %v23) {field_count = 2 : i64, slot_kinds = array<i8: 1, 2>} : (i64, f64) -> !eco.value
    %v25 = "eco.string_literal"() {value = "record"} : () -> !eco.value
    "eco.dbg"(%v25, %v24) {arg_type_ids = array<i64: 4, 8>} : (!eco.value, !eco.value) -> ()
    %v26 = "eco.project.record"(%v24) {field_index = 1 : i64} : (!eco.value) -> f64
    %v27 = "eco.string_literal"() {value = "ry"} : () -> !eco.value
    "eco.dbg"(%v27, %v26) {arg_type_ids = array<i64: 4, 1>} : (!eco.value, f64) -> ()
    %v28 = "arith.constant"() <{value = 3 : i64}> : () -> i64
    %v29 = "arith.constant"() <{value = 0.25 : f64}> : () -> f64
    %v30 = "eco.construct.record"(%v28, %v29) {field_count = 2 : i64, slot_kinds = array<i8: 1, 2>} : (i64, f64) -> !eco.value
    %v31 = "eco.value.eq"(%v24, %v30) : (!eco.value, !eco.value) -> i1
    %v32 = "eco.string_literal"() {value = "receq"} : () -> !eco.value
    "eco.dbg"(%v32, %v31) {arg_type_ids = array<i64: 4, 3>} : (!eco.value, i1) -> ()
    %v33 = "eco.constant"() {kind = 2 : i32} : () -> !eco.value
    %v34 = "arith.constant"() <{value = 3 : i64}> : () -> i64
    %v35 = "eco.construct.list"(%v34, %v33) {head_kind = 1 : i64, head_unboxed = true} : (i64, !eco.value) -> !eco.value
    %v36 = "arith.constant"() <{value = 2 : i64}> : () -> i64
    %v37 = "eco.construct.list"(%v36, %v35) {head_kind = 1 : i64, head_unboxed = true} : (i64, !eco.value) -> !eco.value
    %v38 = "arith.constant"() <{value = 1 : i64}> : () -> i64
    %v39 = "eco.construct.list"(%v38, %v37) {head_kind = 1 : i64, head_unboxed = true} : (i64, !eco.value) -> !eco.value
    %v40 = "eco.string_literal"() {value = "list"} : () -> !eco.value
    "eco.dbg"(%v40, %v39) {arg_type_ids = array<i64: 4, 6>} : (!eco.value, !eco.value) -> ()
    %v41 = "eco.project.list_head"(%v39) : (!eco.value) -> i64
    %v42 = "eco.string_literal"() {value = "head"} : () -> !eco.value
    "eco.dbg"(%v42, %v41) {arg_type_ids = array<i64: 4, 0>} : (!eco.value, i64) -> ()
    %v43 = "eco.project.list_tail"(%v39) : (!eco.value) -> !eco.value
    %v44 = "eco.string_literal"() {value = "tail"} : () -> !eco.value
    "eco.dbg"(%v44, %v43) {arg_type_ids = array<i64: 4, 6>} : (!eco.value, !eco.value) -> ()
    %v45 = "eco.list.append"(%v39, %v43) : (!eco.value, !eco.value) -> !eco.value
    %v46 = "eco.string_literal"() {value = "append"} : () -> !eco.value
    "eco.dbg"(%v46, %v45) {arg_type_ids = array<i64: 4, 6>} : (!eco.value, !eco.value) -> ()
    %v47 = "eco.constant"() {kind = 2 : i32} : () -> !eco.value
    %v48 = "eco.list.append"(%v47, %v43) : (!eco.value, !eco.value) -> !eco.value
    %v49 = "eco.string_literal"() {value = "append_nil"} : () -> !eco.value
    "eco.dbg"(%v49, %v48) {arg_type_ids = array<i64: 4, 6>} : (!eco.value, !eco.value) -> ()
    %v50 = "arith.constant"() <{value = 9 : i64}> : () -> i64
    %v51 = "eco.construct.custom"(%v50) {constructor = "Just", size = 1 : i64, slot_kinds = array<i8: 1>, tag = 0 : i64} : (i64) -> !eco.value
    %v52 = "eco.project.custom"(%v51) {field_index = 0 : i64} : (!eco.value) -> i64
    %v53 = "eco.string_literal"() {value = "just_field"} : () -> !eco.value
    "eco.dbg"(%v53, %v52) {arg_type_ids = array<i64: 4, 0>} : (!eco.value, i64) -> ()
    %v54 = "arith.constant"() <{value = 9 : i64}> : () -> i64
    %v55 = "eco.construct.custom"(%v54) {constructor = "Just", size = 1 : i64, slot_kinds = array<i8: 1>, tag = 0 : i64} : (i64) -> !eco.value
    %v56 = "eco.value.eq"(%v51, %v55) : (!eco.value, !eco.value) -> i1
    %v57 = "eco.string_literal"() {value = "custeq"} : () -> !eco.value
    "eco.dbg"(%v57, %v56) {arg_type_ids = array<i64: 4, 3>} : (!eco.value, i1) -> ()
    %v58 = "eco.constant.null_cons"() {tag = 1 : i64} : () -> !eco.value
    %v59 = "eco.value.eq"(%v51, %v58) : (!eco.value, !eco.value) -> i1
    %v60 = "eco.string_literal"() {value = "custne"} : () -> !eco.value
    "eco.dbg"(%v60, %v59) {arg_type_ids = array<i64: 4, 3>} : (!eco.value, i1) -> ()
    %v61 = "arith.constant"() <{value = -5 : i64}> : () -> i64
    %v62 = "eco.box"(%v61) : (i64) -> !eco.value
    %v63 = "eco.unbox"(%v62) : (!eco.value) -> i64
    %v64 = "eco.string_literal"() {value = "unbox"} : () -> !eco.value
    "eco.dbg"(%v64, %v63) {arg_type_ids = array<i64: 4, 0>} : (!eco.value, i64) -> ()
    %v65 = "arith.constant"() <{value = false}> : () -> i1
    %v66 = "eco.box"(%v65) : (i1) -> !eco.value
    %v67 = "eco.string_literal"() {value = "boxbool"} : () -> !eco.value
    "eco.dbg"(%v67, %v66) {arg_type_ids = array<i64: 4, 3>} : (!eco.value, !eco.value) -> ()
    %v68 = "eco.unbox"(%v66) : (!eco.value) -> i1
    %v69 = "eco.bool.not"(%v68) : (i1) -> i1
    %v70 = "eco.string_literal"() {value = "unboxbool"} : () -> !eco.value
    "eco.dbg"(%v70, %v69) {arg_type_ids = array<i64: 4, 3>} : (!eco.value, i1) -> ()
    %v71 = "arith.constant"() <{value = 128512 : i32}> : () -> i32
    %v72 = "eco.box"(%v71) : (i32) -> !eco.value
    %v73 = "eco.string_literal"() {value = "boxchar"} : () -> !eco.value
    "eco.dbg"(%v73, %v72) {arg_type_ids = array<i64: 4, 2>} : (!eco.value, !eco.value) -> ()
    %v74 = "eco.constant"() {kind = 1 : i32} : () -> !eco.value
    %v75 = "eco.string_literal"() {value = "const_true"} : () -> !eco.value
    "eco.dbg"(%v75, %v74) {arg_type_ids = array<i64: 4, 3>} : (!eco.value, !eco.value) -> ()
    %v76 = "eco.string_literal"() {value = "ab"} : () -> !eco.value
    %v77 = "eco.string_literal"() {value = "cd"} : () -> !eco.value
    %v78 = "eco.string.append"(%v76, %v77) : (!eco.value, !eco.value) -> !eco.value
    %v79 = "eco.string_literal"() {value = "sappend"} : () -> !eco.value
    "eco.dbg"(%v79, %v78) {arg_type_ids = array<i64: 4, 4>} : (!eco.value, !eco.value) -> ()
    %v80 = "eco.constant"() {kind = 2 : i32} : () -> !eco.value
    %v81 = "eco.string_literal"() {value = "x"} : () -> !eco.value
    %v82 = "eco.string.append"(%v80, %v81) : (!eco.value, !eco.value) -> !eco.value
    %v83 = "eco.string_literal"() {value = "sappend_e"} : () -> !eco.value
    "eco.dbg"(%v83, %v82) {arg_type_ids = array<i64: 4, 4>} : (!eco.value, !eco.value) -> ()
    %v84 = "eco.string_literal"() {value = "a"} : () -> !eco.value
    %v85 = "eco.string_literal"() {value = "b"} : () -> !eco.value
    %v86 = "eco.string.cmp3"(%v84, %v85) : (!eco.value, !eco.value) -> i64
    %v87 = "arith.constant"() <{value = 0 : i64}> : () -> i64
    %v88 = "eco.int.lt"(%v86, %v87) : (i64, i64) -> i1
    %v89 = "eco.string_literal"() {value = "scmp3"} : () -> !eco.value
    "eco.dbg"(%v89, %v88) {arg_type_ids = array<i64: 4, 3>} : (!eco.value, i1) -> ()
    %v90 = "eco.string_literal"() {value = "b"} : () -> !eco.value
    %v91 = "eco.constant"() {kind = 2 : i32} : () -> !eco.value
    %v92 = "eco.string.cmp_order"(%v90, %v91) : (!eco.value, !eco.value) -> !eco.value
    %v93 = "eco.string_literal"() {value = "sorder"} : () -> !eco.value
    "eco.dbg"(%v93, %v92) {arg_type_ids = array<i64: 4, 9>} : (!eco.value, !eco.value) -> ()
    %v94 = "eco.constant"() {kind = 2 : i32} : () -> !eco.value
    %v95 = "eco.string_literal"() {value = ""} : () -> !eco.value
    %v96 = "eco.string.eq"(%v94, %v95) : (!eco.value, !eco.value) -> i1
    %v97 = "eco.string_literal"() {value = "seq_empty"} : () -> !eco.value
    "eco.dbg"(%v97, %v96) {arg_type_ids = array<i64: 4, 3>} : (!eco.value, i1) -> ()
    %v98 = "eco.string_literal"() {value = "h\C3\A9llo \F0\9F\98\80"} : () -> !eco.value
    %v99 = "eco.string_literal"() {value = "literal_unicode"} : () -> !eco.value
    "eco.dbg"(%v99, %v98) {arg_type_ids = array<i64: 4, 4>} : (!eco.value, !eco.value) -> ()
    %v100 = "arith.constant"() <{value = 1 : i64}> : () -> i64
    %v101 = "eco.string_literal"() {value = "one"} : () -> !eco.value
    %v102 = "eco.make.tuple2"(%v100, %v101) : (i64, !eco.value) -> !eco.tuple2<i64, !eco.value>
    %v103 = "eco.project.tuple2"(%v102) {field = 0 : i64} : (!eco.tuple2<i64, !eco.value>) -> i64
    %v104 = "eco.string_literal"() {value = "agg_a"} : () -> !eco.value
    "eco.dbg"(%v104, %v103) {arg_type_ids = array<i64: 4, 0>} : (!eco.value, i64) -> ()
    %v105 = "eco.to_heap"(%v102) : (!eco.tuple2<i64, !eco.value>) -> !eco.value
    %v106 = "eco.string_literal"() {value = "to_heap"} : () -> !eco.value
    "eco.dbg"(%v106, %v105) {arg_type_ids = array<i64: 4, 7>} : (!eco.value, !eco.value) -> ()
    %v107 = "arith.constant"() <{value = 1 : i64}> : () -> i64
    %v108 = "eco.string_literal"() {value = "two"} : () -> !eco.value
    %v109 = "arith.constant"() <{value = 3.5 : f64}> : () -> f64
    "eco.dbg"(%v107, %v108, %v109) {arg_type_ids = array<i64: 0, 4, 1>} : (i64, !eco.value, f64) -> ()
    %v110 = "eco.constant"() {kind = 2 : i32} : () -> !eco.value
    "eco.return"(%v110) : (!eco.value) -> ()
  }) : () -> ()
  "func.func"() <{function_type = () -> (!eco.value), sym_name = "main", sym_visibility = "private"}> ({
    %v1 = "eco.call"() {callee = @heap_main} : () -> !eco.value
    "eco.return"(%v1) : (!eco.value) -> ()
  }) : () -> ()
  "eco.type_table"() {types = [[0, 0, 0], [1, 0, 1], [2, 0, 2], [3, 0, 3], [4, 0, 4], [5, 0, 5], [6, 1, 0], [7, 2, 2, 0, 2], [8, 3, 2, 2], [9, 4, 0, 3], [10, 4, 3, 2], [11, 1, 4]], fields = [[0, 0], [1, 4], [2, 0], [3, 1], [4, 0]], ctors = [[0, 5, 0, 0], [1, 6, 0, 0], [2, 7, 0, 0], [0, 8, 4, 1], [1, 9, 0, 0]], func_args = [], strings = ["field0", "field1", "x", "y", "field0", "LT", "EQ", "GT", "Just", "Nothing"]} : () -> ()
}) : () -> ()
