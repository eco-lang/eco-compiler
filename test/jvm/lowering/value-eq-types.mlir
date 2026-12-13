// eco.value.eq with a type_id (valueEqTypes; H14 stage 2, EcoToJvmEquality.h): a String by
// Rt.stringEq, a type with a generated <pkg>Eq.eq$<id> by that method, a recursive type and a site
// without type_id by Rt.valueEq. Hand-written for the edges compiled code rarely reaches: the same
// object holding a NaN (equal) against two objects (unequal), a type variable slot holding boxed
// Floats (the eq class's slot$ helper), nullary constructors against constructors, tags the type does
// not declare (Structural decides), a recursive type, lists of Floats (NaN, -0.0, a shared tail,
// different lengths), "" against Empty, a Bool field, hash-slotted
// constructors (<Layout>$H, hash_slot) against plain ones. Types: 6 P = P Float a | Q, 7 Tree = Leaf |
// Node Tree Int Tree, 8 List Float, 9 { x : Float, s : String }, 10 Pair Int Bool.
// Expected output: native `ecoc -emit=jit` (2026-12-13), its banner lines aside.
// CHECK: p_same_nan_object: True
// CHECK: p_two_nan_objects: False
// CHECK: p_poly_double_equal: True
// CHECK: p_poly_nan_two_boxes: False
// CHECK: p_zeros: True
// CHECK: p_poly_string: True
// CHECK: q_q: True
// CHECK: p_q: False
// CHECK: q_p: False
// CHECK: tag5_tag5: True
// CHECK: tag5_tag5_differ: False
// CHECK: tag5_p: False
// CHECK: p_tag5: False
// CHECK: tree_equal: True
// CHECK: tree_differ: False
// CHECK: list_equal: True
// CHECK: list_shorter: False
// CHECK: list_longer: False
// CHECK: list_empty: True
// CHECK: list_empty_cell: False
// CHECK: list_nan: False
// CHECK: list_nan_same: True
// CHECK: list_zero: True
// CHECK: list_shared_tail: True
// CHECK: rec_equal: True
// CHECK: rec_string_differs: False
// CHECK: rec_empty_string: True
// CHECK: string_empty: True
// CHECK: string_vs_empty: False
// CHECK: empty_vs_string: False
// CHECK: string_equal: True
// CHECK: pair_equal: True
// CHECK: pair_bool_differs: False
// CHECK: pair_slotted_plain: True
// CHECK: pair_plain_slotted: True
// CHECK: pair_slotted_slotted: True
// CHECK: pair_slotted_differs: False
// CHECK: untyped_equal: True
// CHECK: untyped_differ: False
module {
  func.func @main() -> i64 {
    %v1 = "arith.constant"() <{value = 0.0 : f64}> : () -> f64
    %v2 = "arith.divf"(%v1, %v1) : (f64, f64) -> f64
    %v3 = "arith.constant"() <{value = 2.0 : f64}> : () -> f64
    %v4 = "eco.box"(%v3) : (f64) -> !eco.value
    %v5 = "eco.construct.custom"(%v2, %v4) {size = 2 : i64, slot_kinds = array<i8: 2, 0>, tag = 0 : i64} : (f64, !eco.value) -> !eco.value
    %v6 = "eco.value.eq"(%v5, %v5) {type_id = 6 : i64} : (!eco.value, !eco.value) -> i1
    %v7 = "eco.string_literal"() {value = "p_same_nan_object"} : () -> !eco.value
    %v8 = "eco.box"(%v6) : (i1) -> !eco.value
    "eco.dbg"(%v7, %v8) {arg_type_ids = array<i64: 4, 3>} : (!eco.value, !eco.value) -> ()
    %v9 = "eco.construct.custom"(%v2, %v4) {size = 2 : i64, slot_kinds = array<i8: 2, 0>, tag = 0 : i64} : (f64, !eco.value) -> !eco.value
    %v10 = "eco.value.eq"(%v5, %v9) {type_id = 6 : i64} : (!eco.value, !eco.value) -> i1
    %v11 = "eco.string_literal"() {value = "p_two_nan_objects"} : () -> !eco.value
    %v12 = "eco.box"(%v10) : (i1) -> !eco.value
    "eco.dbg"(%v11, %v12) {arg_type_ids = array<i64: 4, 3>} : (!eco.value, !eco.value) -> ()
    %v13 = "arith.constant"() <{value = 1.0 : f64}> : () -> f64
    %v14 = "arith.constant"() <{value = 2.0 : f64}> : () -> f64
    %v15 = "eco.box"(%v14) : (f64) -> !eco.value
    %v16 = "eco.construct.custom"(%v13, %v15) {size = 2 : i64, slot_kinds = array<i8: 2, 0>, tag = 0 : i64} : (f64, !eco.value) -> !eco.value
    %v17 = "arith.constant"() <{value = 2.0 : f64}> : () -> f64
    %v18 = "eco.box"(%v17) : (f64) -> !eco.value
    %v19 = "eco.construct.custom"(%v13, %v18) {size = 2 : i64, slot_kinds = array<i8: 2, 0>, tag = 0 : i64} : (f64, !eco.value) -> !eco.value
    %v20 = "eco.value.eq"(%v16, %v19) {type_id = 6 : i64} : (!eco.value, !eco.value) -> i1
    %v21 = "eco.string_literal"() {value = "p_poly_double_equal"} : () -> !eco.value
    %v22 = "eco.box"(%v20) : (i1) -> !eco.value
    "eco.dbg"(%v21, %v22) {arg_type_ids = array<i64: 4, 3>} : (!eco.value, !eco.value) -> ()
    %v23 = "arith.constant"() <{value = 0.0 : f64}> : () -> f64
    %v24 = "arith.divf"(%v23, %v23) : (f64, f64) -> f64
    %v25 = "eco.box"(%v24) : (f64) -> !eco.value
    %v26 = "eco.construct.custom"(%v13, %v25) {size = 2 : i64, slot_kinds = array<i8: 2, 0>, tag = 0 : i64} : (f64, !eco.value) -> !eco.value
    %v27 = "arith.constant"() <{value = 0.0 : f64}> : () -> f64
    %v28 = "arith.divf"(%v27, %v27) : (f64, f64) -> f64
    %v29 = "eco.box"(%v28) : (f64) -> !eco.value
    %v30 = "eco.construct.custom"(%v13, %v29) {size = 2 : i64, slot_kinds = array<i8: 2, 0>, tag = 0 : i64} : (f64, !eco.value) -> !eco.value
    %v31 = "eco.value.eq"(%v26, %v30) {type_id = 6 : i64} : (!eco.value, !eco.value) -> i1
    %v32 = "eco.string_literal"() {value = "p_poly_nan_two_boxes"} : () -> !eco.value
    %v33 = "eco.box"(%v31) : (i1) -> !eco.value
    "eco.dbg"(%v32, %v33) {arg_type_ids = array<i64: 4, 3>} : (!eco.value, !eco.value) -> ()
    %v34 = "arith.constant"() <{value = 0.0 : f64}> : () -> f64
    %v35 = "arith.constant"() <{value = -0.0 : f64}> : () -> f64
    %v36 = "eco.box"(%v35) : (f64) -> !eco.value
    %v37 = "eco.construct.custom"(%v34, %v36) {size = 2 : i64, slot_kinds = array<i8: 2, 0>, tag = 0 : i64} : (f64, !eco.value) -> !eco.value
    %v38 = "arith.constant"() <{value = -0.0 : f64}> : () -> f64
    %v39 = "arith.constant"() <{value = 0.0 : f64}> : () -> f64
    %v40 = "eco.box"(%v39) : (f64) -> !eco.value
    %v41 = "eco.construct.custom"(%v38, %v40) {size = 2 : i64, slot_kinds = array<i8: 2, 0>, tag = 0 : i64} : (f64, !eco.value) -> !eco.value
    %v42 = "eco.value.eq"(%v37, %v41) {type_id = 6 : i64} : (!eco.value, !eco.value) -> i1
    %v43 = "eco.string_literal"() {value = "p_zeros"} : () -> !eco.value
    %v44 = "eco.box"(%v42) : (i1) -> !eco.value
    "eco.dbg"(%v43, %v44) {arg_type_ids = array<i64: 4, 3>} : (!eco.value, !eco.value) -> ()
    %v45 = "eco.string_literal"() {value = "s"} : () -> !eco.value
    %v46 = "eco.construct.custom"(%v13, %v45) {size = 2 : i64, slot_kinds = array<i8: 2, 0>, tag = 0 : i64} : (f64, !eco.value) -> !eco.value
    %v47 = "eco.string_literal"() {value = "s"} : () -> !eco.value
    %v48 = "eco.construct.custom"(%v13, %v47) {size = 2 : i64, slot_kinds = array<i8: 2, 0>, tag = 0 : i64} : (f64, !eco.value) -> !eco.value
    %v49 = "eco.value.eq"(%v46, %v48) {type_id = 6 : i64} : (!eco.value, !eco.value) -> i1
    %v50 = "eco.string_literal"() {value = "p_poly_string"} : () -> !eco.value
    %v51 = "eco.box"(%v49) : (i1) -> !eco.value
    "eco.dbg"(%v50, %v51) {arg_type_ids = array<i64: 4, 3>} : (!eco.value, !eco.value) -> ()
    %v52 = "eco.constant.null_cons"() {tag = 1 : i64} : () -> !eco.value
    %v53 = "eco.constant.null_cons"() {tag = 1 : i64} : () -> !eco.value
    %v54 = "eco.value.eq"(%v52, %v53) {type_id = 6 : i64} : (!eco.value, !eco.value) -> i1
    %v55 = "eco.string_literal"() {value = "q_q"} : () -> !eco.value
    %v56 = "eco.box"(%v54) : (i1) -> !eco.value
    "eco.dbg"(%v55, %v56) {arg_type_ids = array<i64: 4, 3>} : (!eco.value, !eco.value) -> ()
    %v57 = "eco.value.eq"(%v16, %v52) {type_id = 6 : i64} : (!eco.value, !eco.value) -> i1
    %v58 = "eco.string_literal"() {value = "p_q"} : () -> !eco.value
    %v59 = "eco.box"(%v57) : (i1) -> !eco.value
    "eco.dbg"(%v58, %v59) {arg_type_ids = array<i64: 4, 3>} : (!eco.value, !eco.value) -> ()
    %v60 = "eco.value.eq"(%v52, %v16) {type_id = 6 : i64} : (!eco.value, !eco.value) -> i1
    %v61 = "eco.string_literal"() {value = "q_p"} : () -> !eco.value
    %v62 = "eco.box"(%v60) : (i1) -> !eco.value
    "eco.dbg"(%v61, %v62) {arg_type_ids = array<i64: 4, 3>} : (!eco.value, !eco.value) -> ()
    %v63 = "eco.construct.custom"(%v13) {size = 1 : i64, slot_kinds = array<i8: 2>, tag = 5 : i64} : (f64) -> !eco.value
    %v64 = "eco.construct.custom"(%v13) {size = 1 : i64, slot_kinds = array<i8: 2>, tag = 5 : i64} : (f64) -> !eco.value
    %v65 = "arith.constant"() <{value = 3.0 : f64}> : () -> f64
    %v66 = "eco.construct.custom"(%v65) {size = 1 : i64, slot_kinds = array<i8: 2>, tag = 5 : i64} : (f64) -> !eco.value
    %v67 = "eco.value.eq"(%v63, %v64) {type_id = 6 : i64} : (!eco.value, !eco.value) -> i1
    %v68 = "eco.string_literal"() {value = "tag5_tag5"} : () -> !eco.value
    %v69 = "eco.box"(%v67) : (i1) -> !eco.value
    "eco.dbg"(%v68, %v69) {arg_type_ids = array<i64: 4, 3>} : (!eco.value, !eco.value) -> ()
    %v70 = "eco.value.eq"(%v63, %v66) {type_id = 6 : i64} : (!eco.value, !eco.value) -> i1
    %v71 = "eco.string_literal"() {value = "tag5_tag5_differ"} : () -> !eco.value
    %v72 = "eco.box"(%v70) : (i1) -> !eco.value
    "eco.dbg"(%v71, %v72) {arg_type_ids = array<i64: 4, 3>} : (!eco.value, !eco.value) -> ()
    %v73 = "eco.value.eq"(%v63, %v16) {type_id = 6 : i64} : (!eco.value, !eco.value) -> i1
    %v74 = "eco.string_literal"() {value = "tag5_p"} : () -> !eco.value
    %v75 = "eco.box"(%v73) : (i1) -> !eco.value
    "eco.dbg"(%v74, %v75) {arg_type_ids = array<i64: 4, 3>} : (!eco.value, !eco.value) -> ()
    %v76 = "eco.value.eq"(%v16, %v63) {type_id = 6 : i64} : (!eco.value, !eco.value) -> i1
    %v77 = "eco.string_literal"() {value = "p_tag5"} : () -> !eco.value
    %v78 = "eco.box"(%v76) : (i1) -> !eco.value
    "eco.dbg"(%v77, %v78) {arg_type_ids = array<i64: 4, 3>} : (!eco.value, !eco.value) -> ()
    %v79 = "eco.constant.null_cons"() {tag = 0 : i64} : () -> !eco.value
    %v80 = "arith.constant"() <{value = 1 : i64}> : () -> i64
    %v81 = "eco.construct.custom"(%v79, %v80, %v79) {size = 3 : i64, slot_kinds = array<i8: 0, 1, 0>, tag = 1 : i64} : (!eco.value, i64, !eco.value) -> !eco.value
    %v82 = "arith.constant"() <{value = 2 : i64}> : () -> i64
    %v83 = "eco.construct.custom"(%v81, %v82, %v79) {size = 3 : i64, slot_kinds = array<i8: 0, 1, 0>, tag = 1 : i64} : (!eco.value, i64, !eco.value) -> !eco.value
    %v84 = "arith.constant"() <{value = 1 : i64}> : () -> i64
    %v85 = "eco.construct.custom"(%v79, %v84, %v79) {size = 3 : i64, slot_kinds = array<i8: 0, 1, 0>, tag = 1 : i64} : (!eco.value, i64, !eco.value) -> !eco.value
    %v86 = "arith.constant"() <{value = 2 : i64}> : () -> i64
    %v87 = "eco.construct.custom"(%v85, %v86, %v79) {size = 3 : i64, slot_kinds = array<i8: 0, 1, 0>, tag = 1 : i64} : (!eco.value, i64, !eco.value) -> !eco.value
    %v88 = "arith.constant"() <{value = 3 : i64}> : () -> i64
    %v89 = "eco.construct.custom"(%v79, %v88, %v79) {size = 3 : i64, slot_kinds = array<i8: 0, 1, 0>, tag = 1 : i64} : (!eco.value, i64, !eco.value) -> !eco.value
    %v90 = "arith.constant"() <{value = 2 : i64}> : () -> i64
    %v91 = "eco.construct.custom"(%v89, %v90, %v79) {size = 3 : i64, slot_kinds = array<i8: 0, 1, 0>, tag = 1 : i64} : (!eco.value, i64, !eco.value) -> !eco.value
    %v92 = "eco.value.eq"(%v83, %v87) {type_id = 7 : i64} : (!eco.value, !eco.value) -> i1
    %v93 = "eco.string_literal"() {value = "tree_equal"} : () -> !eco.value
    %v94 = "eco.box"(%v92) : (i1) -> !eco.value
    "eco.dbg"(%v93, %v94) {arg_type_ids = array<i64: 4, 3>} : (!eco.value, !eco.value) -> ()
    %v95 = "eco.value.eq"(%v83, %v91) {type_id = 7 : i64} : (!eco.value, !eco.value) -> i1
    %v96 = "eco.string_literal"() {value = "tree_differ"} : () -> !eco.value
    %v97 = "eco.box"(%v95) : (i1) -> !eco.value
    "eco.dbg"(%v96, %v97) {arg_type_ids = array<i64: 4, 3>} : (!eco.value, !eco.value) -> ()
    %v98 = "eco.constant"() {kind = 2 : i32} : () -> !eco.value
    %v99 = "arith.constant"() <{value = 2.5 : f64}> : () -> f64
    %v100 = "eco.construct.list"(%v99, %v98) {head_kind = 2 : i64, head_unboxed = true} : (f64, !eco.value) -> !eco.value
    %v101 = "eco.construct.list"(%v13, %v100) {head_kind = 2 : i64, head_unboxed = true} : (f64, !eco.value) -> !eco.value
    %v102 = "arith.constant"() <{value = 2.5 : f64}> : () -> f64
    %v103 = "eco.construct.list"(%v102, %v98) {head_kind = 2 : i64, head_unboxed = true} : (f64, !eco.value) -> !eco.value
    %v104 = "eco.construct.list"(%v13, %v103) {head_kind = 2 : i64, head_unboxed = true} : (f64, !eco.value) -> !eco.value
    %v105 = "eco.value.eq"(%v101, %v104) {type_id = 8 : i64} : (!eco.value, !eco.value) -> i1
    %v106 = "eco.string_literal"() {value = "list_equal"} : () -> !eco.value
    %v107 = "eco.box"(%v105) : (i1) -> !eco.value
    "eco.dbg"(%v106, %v107) {arg_type_ids = array<i64: 4, 3>} : (!eco.value, !eco.value) -> ()
    %v108 = "eco.construct.list"(%v13, %v98) {head_kind = 2 : i64, head_unboxed = true} : (f64, !eco.value) -> !eco.value
    %v109 = "eco.value.eq"(%v101, %v108) {type_id = 8 : i64} : (!eco.value, !eco.value) -> i1
    %v110 = "eco.string_literal"() {value = "list_shorter"} : () -> !eco.value
    %v111 = "eco.box"(%v109) : (i1) -> !eco.value
    "eco.dbg"(%v110, %v111) {arg_type_ids = array<i64: 4, 3>} : (!eco.value, !eco.value) -> ()
    %v112 = "eco.value.eq"(%v108, %v101) {type_id = 8 : i64} : (!eco.value, !eco.value) -> i1
    %v113 = "eco.string_literal"() {value = "list_longer"} : () -> !eco.value
    %v114 = "eco.box"(%v112) : (i1) -> !eco.value
    "eco.dbg"(%v113, %v114) {arg_type_ids = array<i64: 4, 3>} : (!eco.value, !eco.value) -> ()
    %v115 = "eco.constant"() {kind = 2 : i32} : () -> !eco.value
    %v116 = "eco.value.eq"(%v98, %v115) {type_id = 8 : i64} : (!eco.value, !eco.value) -> i1
    %v117 = "eco.string_literal"() {value = "list_empty"} : () -> !eco.value
    %v118 = "eco.box"(%v116) : (i1) -> !eco.value
    "eco.dbg"(%v117, %v118) {arg_type_ids = array<i64: 4, 3>} : (!eco.value, !eco.value) -> ()
    %v119 = "eco.value.eq"(%v98, %v108) {type_id = 8 : i64} : (!eco.value, !eco.value) -> i1
    %v120 = "eco.string_literal"() {value = "list_empty_cell"} : () -> !eco.value
    %v121 = "eco.box"(%v119) : (i1) -> !eco.value
    "eco.dbg"(%v120, %v121) {arg_type_ids = array<i64: 4, 3>} : (!eco.value, !eco.value) -> ()
    %v122 = "arith.constant"() <{value = 0.0 : f64}> : () -> f64
    %v123 = "arith.divf"(%v122, %v122) : (f64, f64) -> f64
    %v124 = "eco.construct.list"(%v123, %v98) {head_kind = 2 : i64, head_unboxed = true} : (f64, !eco.value) -> !eco.value
    %v125 = "arith.constant"() <{value = 0.0 : f64}> : () -> f64
    %v126 = "arith.divf"(%v125, %v125) : (f64, f64) -> f64
    %v127 = "eco.construct.list"(%v126, %v98) {head_kind = 2 : i64, head_unboxed = true} : (f64, !eco.value) -> !eco.value
    %v128 = "eco.value.eq"(%v124, %v127) {type_id = 8 : i64} : (!eco.value, !eco.value) -> i1
    %v129 = "eco.string_literal"() {value = "list_nan"} : () -> !eco.value
    %v130 = "eco.box"(%v128) : (i1) -> !eco.value
    "eco.dbg"(%v129, %v130) {arg_type_ids = array<i64: 4, 3>} : (!eco.value, !eco.value) -> ()
    %v131 = "eco.value.eq"(%v124, %v124) {type_id = 8 : i64} : (!eco.value, !eco.value) -> i1
    %v132 = "eco.string_literal"() {value = "list_nan_same"} : () -> !eco.value
    %v133 = "eco.box"(%v131) : (i1) -> !eco.value
    "eco.dbg"(%v132, %v133) {arg_type_ids = array<i64: 4, 3>} : (!eco.value, !eco.value) -> ()
    %v134 = "arith.constant"() <{value = 0.0 : f64}> : () -> f64
    %v135 = "eco.construct.list"(%v134, %v98) {head_kind = 2 : i64, head_unboxed = true} : (f64, !eco.value) -> !eco.value
    %v136 = "arith.constant"() <{value = -0.0 : f64}> : () -> f64
    %v137 = "eco.construct.list"(%v136, %v98) {head_kind = 2 : i64, head_unboxed = true} : (f64, !eco.value) -> !eco.value
    %v138 = "eco.value.eq"(%v135, %v137) {type_id = 8 : i64} : (!eco.value, !eco.value) -> i1
    %v139 = "eco.string_literal"() {value = "list_zero"} : () -> !eco.value
    %v140 = "eco.box"(%v138) : (i1) -> !eco.value
    "eco.dbg"(%v139, %v140) {arg_type_ids = array<i64: 4, 3>} : (!eco.value, !eco.value) -> ()
    %v141 = "arith.constant"() <{value = 9.0 : f64}> : () -> f64
    %v142 = "eco.construct.list"(%v141, %v98) {head_kind = 2 : i64, head_unboxed = true} : (f64, !eco.value) -> !eco.value
    %v143 = "eco.construct.list"(%v13, %v142) {head_kind = 2 : i64, head_unboxed = true} : (f64, !eco.value) -> !eco.value
    %v144 = "eco.construct.list"(%v13, %v142) {head_kind = 2 : i64, head_unboxed = true} : (f64, !eco.value) -> !eco.value
    %v145 = "eco.value.eq"(%v143, %v144) {type_id = 8 : i64} : (!eco.value, !eco.value) -> i1
    %v146 = "eco.string_literal"() {value = "list_shared_tail"} : () -> !eco.value
    %v147 = "eco.box"(%v145) : (i1) -> !eco.value
    "eco.dbg"(%v146, %v147) {arg_type_ids = array<i64: 4, 3>} : (!eco.value, !eco.value) -> ()
    %v148 = "arith.constant"() <{value = 1.5 : f64}> : () -> f64
    %v149 = "eco.string_literal"() {value = "ab"} : () -> !eco.value
    %v150 = "eco.construct.record"(%v148, %v149) {field_count = 2 : i64, slot_kinds = array<i8: 2, 0>} : (f64, !eco.value) -> !eco.value
    %v151 = "arith.constant"() <{value = 1.5 : f64}> : () -> f64
    %v152 = "eco.string_literal"() {value = "ab"} : () -> !eco.value
    %v153 = "eco.construct.record"(%v151, %v152) {field_count = 2 : i64, slot_kinds = array<i8: 2, 0>} : (f64, !eco.value) -> !eco.value
    %v154 = "arith.constant"() <{value = 1.5 : f64}> : () -> f64
    %v155 = "eco.string_literal"() {value = "ac"} : () -> !eco.value
    %v156 = "eco.construct.record"(%v154, %v155) {field_count = 2 : i64, slot_kinds = array<i8: 2, 0>} : (f64, !eco.value) -> !eco.value
    %v157 = "eco.value.eq"(%v150, %v153) {type_id = 9 : i64} : (!eco.value, !eco.value) -> i1
    %v158 = "eco.string_literal"() {value = "rec_equal"} : () -> !eco.value
    %v159 = "eco.box"(%v157) : (i1) -> !eco.value
    "eco.dbg"(%v158, %v159) {arg_type_ids = array<i64: 4, 3>} : (!eco.value, !eco.value) -> ()
    %v160 = "eco.value.eq"(%v150, %v156) {type_id = 9 : i64} : (!eco.value, !eco.value) -> i1
    %v161 = "eco.string_literal"() {value = "rec_string_differs"} : () -> !eco.value
    %v162 = "eco.box"(%v160) : (i1) -> !eco.value
    "eco.dbg"(%v161, %v162) {arg_type_ids = array<i64: 4, 3>} : (!eco.value, !eco.value) -> ()
    %v163 = "arith.constant"() <{value = 1.5 : f64}> : () -> f64
    %v164 = "eco.string_literal"() {value = ""} : () -> !eco.value
    %v165 = "eco.construct.record"(%v163, %v164) {field_count = 2 : i64, slot_kinds = array<i8: 2, 0>} : (f64, !eco.value) -> !eco.value
    %v166 = "arith.constant"() <{value = 1.5 : f64}> : () -> f64
    %v167 = "eco.constant"() {kind = 2 : i32} : () -> !eco.value
    %v168 = "eco.construct.record"(%v166, %v167) {field_count = 2 : i64, slot_kinds = array<i8: 2, 0>} : (f64, !eco.value) -> !eco.value
    %v169 = "eco.value.eq"(%v165, %v168) {type_id = 9 : i64} : (!eco.value, !eco.value) -> i1
    %v170 = "eco.string_literal"() {value = "rec_empty_string"} : () -> !eco.value
    %v171 = "eco.box"(%v169) : (i1) -> !eco.value
    "eco.dbg"(%v170, %v171) {arg_type_ids = array<i64: 4, 3>} : (!eco.value, !eco.value) -> ()
    %v172 = "eco.string_literal"() {value = ""} : () -> !eco.value
    %v173 = "eco.constant"() {kind = 2 : i32} : () -> !eco.value
    %v174 = "eco.value.eq"(%v172, %v173) {type_id = 4 : i64} : (!eco.value, !eco.value) -> i1
    %v175 = "eco.string_literal"() {value = "string_empty"} : () -> !eco.value
    %v176 = "eco.box"(%v174) : (i1) -> !eco.value
    "eco.dbg"(%v175, %v176) {arg_type_ids = array<i64: 4, 3>} : (!eco.value, !eco.value) -> ()
    %v177 = "eco.string_literal"() {value = "a"} : () -> !eco.value
    %v178 = "eco.constant"() {kind = 2 : i32} : () -> !eco.value
    %v179 = "eco.value.eq"(%v177, %v178) {type_id = 4 : i64} : (!eco.value, !eco.value) -> i1
    %v180 = "eco.string_literal"() {value = "string_vs_empty"} : () -> !eco.value
    %v181 = "eco.box"(%v179) : (i1) -> !eco.value
    "eco.dbg"(%v180, %v181) {arg_type_ids = array<i64: 4, 3>} : (!eco.value, !eco.value) -> ()
    %v182 = "eco.constant"() {kind = 2 : i32} : () -> !eco.value
    %v183 = "eco.string_literal"() {value = "a"} : () -> !eco.value
    %v184 = "eco.value.eq"(%v182, %v183) {type_id = 4 : i64} : (!eco.value, !eco.value) -> i1
    %v185 = "eco.string_literal"() {value = "empty_vs_string"} : () -> !eco.value
    %v186 = "eco.box"(%v184) : (i1) -> !eco.value
    "eco.dbg"(%v185, %v186) {arg_type_ids = array<i64: 4, 3>} : (!eco.value, !eco.value) -> ()
    %v187 = "eco.string_literal"() {value = "abc"} : () -> !eco.value
    %v188 = "eco.string_literal"() {value = "abc"} : () -> !eco.value
    %v189 = "eco.value.eq"(%v187, %v188) {type_id = 4 : i64} : (!eco.value, !eco.value) -> i1
    %v190 = "eco.string_literal"() {value = "string_equal"} : () -> !eco.value
    %v191 = "eco.box"(%v189) : (i1) -> !eco.value
    "eco.dbg"(%v190, %v191) {arg_type_ids = array<i64: 4, 3>} : (!eco.value, !eco.value) -> ()
    %v192 = "arith.constant"() <{value = 1 : i64}> : () -> i64
    %v193 = "arith.constant"() <{value = true}> : () -> i1
    %v194 = "eco.box"(%v193) : (i1) -> !eco.value
    %v195 = "eco.construct.custom"(%v192, %v194) {size = 2 : i64, slot_kinds = array<i8: 1, 0>, tag = 0 : i64} : (i64, !eco.value) -> !eco.value
    %v196 = "arith.constant"() <{value = 1 : i64}> : () -> i64
    %v197 = "arith.constant"() <{value = true}> : () -> i1
    %v198 = "eco.box"(%v197) : (i1) -> !eco.value
    %v199 = "eco.construct.custom"(%v196, %v198) {size = 2 : i64, slot_kinds = array<i8: 1, 0>, tag = 0 : i64} : (i64, !eco.value) -> !eco.value
    %v200 = "arith.constant"() <{value = 1 : i64}> : () -> i64
    %v201 = "arith.constant"() <{value = false}> : () -> i1
    %v202 = "eco.box"(%v201) : (i1) -> !eco.value
    %v203 = "eco.construct.custom"(%v200, %v202) {size = 2 : i64, slot_kinds = array<i8: 1, 0>, tag = 0 : i64} : (i64, !eco.value) -> !eco.value
    %v204 = "eco.value.eq"(%v195, %v199) {type_id = 10 : i64} : (!eco.value, !eco.value) -> i1
    %v205 = "eco.string_literal"() {value = "pair_equal"} : () -> !eco.value
    %v206 = "eco.box"(%v204) : (i1) -> !eco.value
    "eco.dbg"(%v205, %v206) {arg_type_ids = array<i64: 4, 3>} : (!eco.value, !eco.value) -> ()
    %v207 = "eco.value.eq"(%v195, %v203) {type_id = 10 : i64} : (!eco.value, !eco.value) -> i1
    %v208 = "eco.string_literal"() {value = "pair_bool_differs"} : () -> !eco.value
    %v209 = "eco.box"(%v207) : (i1) -> !eco.value
    "eco.dbg"(%v208, %v209) {arg_type_ids = array<i64: 4, 3>} : (!eco.value, !eco.value) -> ()
    %v210 = "arith.constant"() <{value = 1 : i64}> : () -> i64
    %v211 = "arith.constant"() <{value = true}> : () -> i1
    %v212 = "eco.box"(%v211) : (i1) -> !eco.value
    %v213 = "eco.construct.custom"(%v210, %v212) {size = 2 : i64, slot_kinds = array<i8: 1, 0>, tag = 0 : i64, hash_slot} : (i64, !eco.value) -> !eco.value
    %v214 = "arith.constant"() <{value = 1 : i64}> : () -> i64
    %v215 = "arith.constant"() <{value = true}> : () -> i1
    %v216 = "eco.box"(%v215) : (i1) -> !eco.value
    %v217 = "eco.construct.custom"(%v214, %v216) {size = 2 : i64, slot_kinds = array<i8: 1, 0>, tag = 0 : i64, hash_slot} : (i64, !eco.value) -> !eco.value
    %v218 = "eco.value.eq"(%v213, %v195) {type_id = 10 : i64} : (!eco.value, !eco.value) -> i1
    %v219 = "eco.string_literal"() {value = "pair_slotted_plain"} : () -> !eco.value
    %v220 = "eco.box"(%v218) : (i1) -> !eco.value
    "eco.dbg"(%v219, %v220) {arg_type_ids = array<i64: 4, 3>} : (!eco.value, !eco.value) -> ()
    %v221 = "eco.value.eq"(%v195, %v213) {type_id = 10 : i64} : (!eco.value, !eco.value) -> i1
    %v222 = "eco.string_literal"() {value = "pair_plain_slotted"} : () -> !eco.value
    %v223 = "eco.box"(%v221) : (i1) -> !eco.value
    "eco.dbg"(%v222, %v223) {arg_type_ids = array<i64: 4, 3>} : (!eco.value, !eco.value) -> ()
    %v224 = "eco.value.eq"(%v213, %v217) {type_id = 10 : i64} : (!eco.value, !eco.value) -> i1
    %v225 = "eco.string_literal"() {value = "pair_slotted_slotted"} : () -> !eco.value
    %v226 = "eco.box"(%v224) : (i1) -> !eco.value
    "eco.dbg"(%v225, %v226) {arg_type_ids = array<i64: 4, 3>} : (!eco.value, !eco.value) -> ()
    %v227 = "eco.value.eq"(%v213, %v203) {type_id = 10 : i64} : (!eco.value, !eco.value) -> i1
    %v228 = "eco.string_literal"() {value = "pair_slotted_differs"} : () -> !eco.value
    %v229 = "eco.box"(%v227) : (i1) -> !eco.value
    "eco.dbg"(%v228, %v229) {arg_type_ids = array<i64: 4, 3>} : (!eco.value, !eco.value) -> ()
    %v230 = "eco.value.eq"(%v16, %v19) : (!eco.value, !eco.value) -> i1
    %v231 = "eco.string_literal"() {value = "untyped_equal"} : () -> !eco.value
    %v232 = "eco.box"(%v230) : (i1) -> !eco.value
    "eco.dbg"(%v231, %v232) {arg_type_ids = array<i64: 4, 3>} : (!eco.value, !eco.value) -> ()
    %v233 = "eco.value.eq"(%v16, %v26) : (!eco.value, !eco.value) -> i1
    %v234 = "eco.string_literal"() {value = "untyped_differ"} : () -> !eco.value
    %v235 = "eco.box"(%v233) : (i1) -> !eco.value
    "eco.dbg"(%v234, %v235) {arg_type_ids = array<i64: 4, 3>} : (!eco.value, !eco.value) -> ()
    %z = "arith.constant"() <{value = 0 : i64}> : () -> i64
    "func.return"(%z) : (i64) -> ()
  }
  "eco.type_table"() {types = [[0, 0, 0], [1, 0, 1], [2, 0, 2], [3, 0, 3], [4, 0, 4], [5, 6, 0], [6, 4, 0, 2], [7, 4, 2, 2], [8, 1, 1], [9, 3, 5, 2], [10, 4, 4, 1]], fields = [[0, 1], [1, 5], [0, 7], [1, 0], [2, 7], [6, 1], [7, 4], [0, 0], [1, 3]], ctors = [[0, 2, 0, 2], [1, 3, 2, 0], [0, 4, 2, 0], [1, 5, 2, 3], [0, 8, 7, 2]], func_args = [], strings = ["field0", "field1", "P", "Q", "Leaf", "Node", "x", "s", "Pair", "field2"]} : () -> ()
}
