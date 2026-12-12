// Scalar ops: eco.int/float/char/bool, arith, cmp_order (R1 §2.1 semantics).
// CHECK: add: 42
// CHECK: sub: -42
// CHECK: mul: -42
// CHECK: div0: 0
// CHECK: divneg: -3
// CHECK: divmin: -9223372036854775808
// CHECK: modby: 2
// CHECK: modby0: 0
// CHECK: remby: -1
// CHECK: shl: 8
// CHECK: shl64: 1
// CHECK: shr: -4
// CHECK: shru: 15
// CHECK: pow: 1024
// CHECK: powneg: 0
// CHECK: and: 8
// CHECK: or: 14
// CHECK: xor: 6
// CHECK: max: 3
// CHECK: negate: -5
// CHECK: abs: 5
// CHECK: complement: -1
// CHECK: popcount: 32
// CHECK: lt: True
// CHECK: ge: False
// CHECK: eq: True
// CHECK: ne: False
// CHECK: fltnan: False
// CHECK: fnenan: True
// CHECK: fge: True
// CHECK: clt: True
// CHECK: ceq: False
// CHECK: fadd: 0.30000000000000004
// CHECK: fdiv0: Infinity
// CHECK: fpow1nan: 1
// CHECK: atan2: 0.7853981633974483
// CHECK: round: 3
// CHECK: roundneg: -2
// CHECK: floor: -1
// CHECK: ceiling: 1
// CHECK: truncate: -1
// CHECK: roundnan: 0
// CHECK: truncbig: 9223372036854775807
// CHECK: fmin: -Infinity
// CHECK: fmax: Infinity
// CHECK: fneg: -Infinity
// CHECK: sqrt: 1.4142135623730951
// CHECK: tan: 0
// CHECK: isnan: True
// CHECK: tofloat: 3
// CHECK: fromint: 'a'
// CHECK: toint: 122
// CHECK: fromintbad: 65533
// CHECK: icmp: LT
// CHECK: fcmpnan: GT
// CHECK: ccmp: EQ
// CHECK: bxor: True
// CHECK: band: False
// CHECK: bnot: True
// CHECK: ult: False
// CHECK: slt: True
// CHECK: select: 1
// CHECK: addi: 11
// CHECK: extui: 1
// CHECK: extsi: -1
// CHECK: extui32: 4294967295
// CHECK: trunci: 1
// CHECK: cmpf_uno: True
// CHECK: cmpf_ord: False
// CHECK: cmpf_one: True
// CHECK: cmpf_onenan: False
// CHECK: cmpf_ueq: True
// CHECK: cmpf_oeq: False
// CHECK: cmpf_une: True
// CHECK: cmpf_ult: True
// CHECK: fromint_s: "-42"
// CHECK: fromfloat_s: "0.1"
"builtin.module"() ({
  "func.func"() <{function_type = () -> (!eco.value), sym_name = "scalar_main", sym_visibility = "private"}> ({
    %v1 = "arith.constant"() <{value = 40 : i64}> : () -> i64
    %v2 = "arith.constant"() <{value = 2 : i64}> : () -> i64
    %v3 = "eco.int.add"(%v1, %v2) : (i64, i64) -> i64
    %v4 = "eco.string_literal"() {value = "add"} : () -> !eco.value
    "eco.dbg"(%v4, %v3) {arg_type_ids = array<i64: 4, 0>} : (!eco.value, i64) -> ()
    %v5 = "arith.constant"() <{value = 2 : i64}> : () -> i64
    %v6 = "arith.constant"() <{value = 44 : i64}> : () -> i64
    %v7 = "eco.int.sub"(%v5, %v6) : (i64, i64) -> i64
    %v8 = "eco.string_literal"() {value = "sub"} : () -> !eco.value
    "eco.dbg"(%v8, %v7) {arg_type_ids = array<i64: 4, 0>} : (!eco.value, i64) -> ()
    %v9 = "arith.constant"() <{value = -6 : i64}> : () -> i64
    %v10 = "arith.constant"() <{value = 7 : i64}> : () -> i64
    %v11 = "eco.int.mul"(%v9, %v10) : (i64, i64) -> i64
    %v12 = "eco.string_literal"() {value = "mul"} : () -> !eco.value
    "eco.dbg"(%v12, %v11) {arg_type_ids = array<i64: 4, 0>} : (!eco.value, i64) -> ()
    %v13 = "arith.constant"() <{value = 7 : i64}> : () -> i64
    %v14 = "arith.constant"() <{value = 0 : i64}> : () -> i64
    %v15 = "eco.int.div"(%v13, %v14) : (i64, i64) -> i64
    %v16 = "eco.string_literal"() {value = "div0"} : () -> !eco.value
    "eco.dbg"(%v16, %v15) {arg_type_ids = array<i64: 4, 0>} : (!eco.value, i64) -> ()
    %v17 = "arith.constant"() <{value = -7 : i64}> : () -> i64
    %v18 = "arith.constant"() <{value = 2 : i64}> : () -> i64
    %v19 = "eco.int.div"(%v17, %v18) : (i64, i64) -> i64
    %v20 = "eco.string_literal"() {value = "divneg"} : () -> !eco.value
    "eco.dbg"(%v20, %v19) {arg_type_ids = array<i64: 4, 0>} : (!eco.value, i64) -> ()
    %v21 = "arith.constant"() <{value = -9223372036854775808 : i64}> : () -> i64
    %v22 = "arith.constant"() <{value = -1 : i64}> : () -> i64
    %v23 = "eco.int.div"(%v21, %v22) : (i64, i64) -> i64
    %v24 = "eco.string_literal"() {value = "divmin"} : () -> !eco.value
    "eco.dbg"(%v24, %v23) {arg_type_ids = array<i64: 4, 0>} : (!eco.value, i64) -> ()
    %v25 = "arith.constant"() <{value = 3 : i64}> : () -> i64
    %v26 = "arith.constant"() <{value = -7 : i64}> : () -> i64
    %v27 = "eco.int.modby"(%v25, %v26) : (i64, i64) -> i64
    %v28 = "eco.string_literal"() {value = "modby"} : () -> !eco.value
    "eco.dbg"(%v28, %v27) {arg_type_ids = array<i64: 4, 0>} : (!eco.value, i64) -> ()
    %v29 = "arith.constant"() <{value = 0 : i64}> : () -> i64
    %v30 = "arith.constant"() <{value = 5 : i64}> : () -> i64
    %v31 = "eco.int.modby"(%v29, %v30) : (i64, i64) -> i64
    %v32 = "eco.string_literal"() {value = "modby0"} : () -> !eco.value
    "eco.dbg"(%v32, %v31) {arg_type_ids = array<i64: 4, 0>} : (!eco.value, i64) -> ()
    %v33 = "arith.constant"() <{value = 3 : i64}> : () -> i64
    %v34 = "arith.constant"() <{value = -7 : i64}> : () -> i64
    %v35 = "eco.int.remainderby"(%v33, %v34) : (i64, i64) -> i64
    %v36 = "eco.string_literal"() {value = "remby"} : () -> !eco.value
    "eco.dbg"(%v36, %v35) {arg_type_ids = array<i64: 4, 0>} : (!eco.value, i64) -> ()
    %v37 = "arith.constant"() <{value = 3 : i64}> : () -> i64
    %v38 = "arith.constant"() <{value = 1 : i64}> : () -> i64
    %v39 = "eco.int.shl"(%v37, %v38) : (i64, i64) -> i64
    %v40 = "eco.string_literal"() {value = "shl"} : () -> !eco.value
    "eco.dbg"(%v40, %v39) {arg_type_ids = array<i64: 4, 0>} : (!eco.value, i64) -> ()
    %v41 = "arith.constant"() <{value = 64 : i64}> : () -> i64
    %v42 = "arith.constant"() <{value = 1 : i64}> : () -> i64
    %v43 = "eco.int.shl"(%v41, %v42) : (i64, i64) -> i64
    %v44 = "eco.string_literal"() {value = "shl64"} : () -> !eco.value
    "eco.dbg"(%v44, %v43) {arg_type_ids = array<i64: 4, 0>} : (!eco.value, i64) -> ()
    %v45 = "arith.constant"() <{value = 1 : i64}> : () -> i64
    %v46 = "arith.constant"() <{value = -8 : i64}> : () -> i64
    %v47 = "eco.int.shr"(%v45, %v46) : (i64, i64) -> i64
    %v48 = "eco.string_literal"() {value = "shr"} : () -> !eco.value
    "eco.dbg"(%v48, %v47) {arg_type_ids = array<i64: 4, 0>} : (!eco.value, i64) -> ()
    %v49 = "arith.constant"() <{value = 60 : i64}> : () -> i64
    %v50 = "arith.constant"() <{value = -1 : i64}> : () -> i64
    %v51 = "eco.int.shru"(%v49, %v50) : (i64, i64) -> i64
    %v52 = "eco.string_literal"() {value = "shru"} : () -> !eco.value
    "eco.dbg"(%v52, %v51) {arg_type_ids = array<i64: 4, 0>} : (!eco.value, i64) -> ()
    %v53 = "arith.constant"() <{value = 2 : i64}> : () -> i64
    %v54 = "arith.constant"() <{value = 10 : i64}> : () -> i64
    %v55 = "eco.int.pow"(%v53, %v54) : (i64, i64) -> i64
    %v56 = "eco.string_literal"() {value = "pow"} : () -> !eco.value
    "eco.dbg"(%v56, %v55) {arg_type_ids = array<i64: 4, 0>} : (!eco.value, i64) -> ()
    %v57 = "arith.constant"() <{value = 2 : i64}> : () -> i64
    %v58 = "arith.constant"() <{value = -1 : i64}> : () -> i64
    %v59 = "eco.int.pow"(%v57, %v58) : (i64, i64) -> i64
    %v60 = "eco.string_literal"() {value = "powneg"} : () -> !eco.value
    "eco.dbg"(%v60, %v59) {arg_type_ids = array<i64: 4, 0>} : (!eco.value, i64) -> ()
    %v61 = "arith.constant"() <{value = 12 : i64}> : () -> i64
    %v62 = "arith.constant"() <{value = 10 : i64}> : () -> i64
    %v63 = "eco.int.and"(%v61, %v62) : (i64, i64) -> i64
    %v64 = "eco.string_literal"() {value = "and"} : () -> !eco.value
    "eco.dbg"(%v64, %v63) {arg_type_ids = array<i64: 4, 0>} : (!eco.value, i64) -> ()
    %v65 = "arith.constant"() <{value = 12 : i64}> : () -> i64
    %v66 = "arith.constant"() <{value = 10 : i64}> : () -> i64
    %v67 = "eco.int.or"(%v65, %v66) : (i64, i64) -> i64
    %v68 = "eco.string_literal"() {value = "or"} : () -> !eco.value
    "eco.dbg"(%v68, %v67) {arg_type_ids = array<i64: 4, 0>} : (!eco.value, i64) -> ()
    %v69 = "arith.constant"() <{value = 12 : i64}> : () -> i64
    %v70 = "arith.constant"() <{value = 10 : i64}> : () -> i64
    %v71 = "eco.int.xor"(%v69, %v70) : (i64, i64) -> i64
    %v72 = "eco.string_literal"() {value = "xor"} : () -> !eco.value
    "eco.dbg"(%v72, %v71) {arg_type_ids = array<i64: 4, 0>} : (!eco.value, i64) -> ()
    %v73 = "arith.constant"() <{value = 3 : i64}> : () -> i64
    %v74 = "arith.constant"() <{value = -9 : i64}> : () -> i64
    %v75 = "eco.int.max"(%v73, %v74) : (i64, i64) -> i64
    %v76 = "eco.string_literal"() {value = "max"} : () -> !eco.value
    "eco.dbg"(%v76, %v75) {arg_type_ids = array<i64: 4, 0>} : (!eco.value, i64) -> ()
    %v77 = "arith.constant"() <{value = 5 : i64}> : () -> i64
    %v78 = "eco.int.negate"(%v77) : (i64) -> i64
    %v79 = "eco.string_literal"() {value = "negate"} : () -> !eco.value
    "eco.dbg"(%v79, %v78) {arg_type_ids = array<i64: 4, 0>} : (!eco.value, i64) -> ()
    %v80 = "arith.constant"() <{value = -5 : i64}> : () -> i64
    %v81 = "eco.int.abs"(%v80) : (i64) -> i64
    %v82 = "eco.string_literal"() {value = "abs"} : () -> !eco.value
    "eco.dbg"(%v82, %v81) {arg_type_ids = array<i64: 4, 0>} : (!eco.value, i64) -> ()
    %v83 = "arith.constant"() <{value = 0 : i64}> : () -> i64
    %v84 = "eco.int.complement"(%v83) : (i64) -> i64
    %v85 = "eco.string_literal"() {value = "complement"} : () -> !eco.value
    "eco.dbg"(%v85, %v84) {arg_type_ids = array<i64: 4, 0>} : (!eco.value, i64) -> ()
    %v86 = "arith.constant"() <{value = -1 : i64}> : () -> i64
    %v87 = "eco.int.popcount32"(%v86) : (i64) -> i64
    %v88 = "eco.string_literal"() {value = "popcount"} : () -> !eco.value
    "eco.dbg"(%v88, %v87) {arg_type_ids = array<i64: 4, 0>} : (!eco.value, i64) -> ()
    %v89 = "arith.constant"() <{value = 1 : i64}> : () -> i64
    %v90 = "arith.constant"() <{value = 2 : i64}> : () -> i64
    %v91 = "eco.int.lt"(%v89, %v90) : (i64, i64) -> i1
    %v92 = "eco.string_literal"() {value = "lt"} : () -> !eco.value
    "eco.dbg"(%v92, %v91) {arg_type_ids = array<i64: 4, 3>} : (!eco.value, i1) -> ()
    %v93 = "arith.constant"() <{value = 1 : i64}> : () -> i64
    %v94 = "arith.constant"() <{value = 2 : i64}> : () -> i64
    %v95 = "eco.int.ge"(%v93, %v94) : (i64, i64) -> i1
    %v96 = "eco.string_literal"() {value = "ge"} : () -> !eco.value
    "eco.dbg"(%v96, %v95) {arg_type_ids = array<i64: 4, 3>} : (!eco.value, i1) -> ()
    %v97 = "arith.constant"() <{value = 7 : i64}> : () -> i64
    %v98 = "arith.constant"() <{value = 7 : i64}> : () -> i64
    %v99 = "eco.int.eq"(%v97, %v98) : (i64, i64) -> i1
    %v100 = "eco.string_literal"() {value = "eq"} : () -> !eco.value
    "eco.dbg"(%v100, %v99) {arg_type_ids = array<i64: 4, 3>} : (!eco.value, i1) -> ()
    %v101 = "arith.constant"() <{value = 7 : i64}> : () -> i64
    %v102 = "arith.constant"() <{value = 7 : i64}> : () -> i64
    %v103 = "eco.int.ne"(%v101, %v102) : (i64, i64) -> i1
    %v104 = "eco.string_literal"() {value = "ne"} : () -> !eco.value
    "eco.dbg"(%v104, %v103) {arg_type_ids = array<i64: 4, 3>} : (!eco.value, i1) -> ()
    %v105 = "arith.constant"() <{value = 0x7FF8000000000000 : f64}> : () -> f64
    %v106 = "arith.constant"() <{value = 1.0 : f64}> : () -> f64
    %v107 = "eco.float.lt"(%v105, %v106) : (f64, f64) -> i1
    %v108 = "eco.string_literal"() {value = "fltnan"} : () -> !eco.value
    "eco.dbg"(%v108, %v107) {arg_type_ids = array<i64: 4, 3>} : (!eco.value, i1) -> ()
    %v109 = "arith.constant"() <{value = 0x7FF8000000000000 : f64}> : () -> f64
    %v110 = "arith.constant"() <{value = 0x7FF8000000000000 : f64}> : () -> f64
    %v111 = "eco.float.ne"(%v109, %v110) : (f64, f64) -> i1
    %v112 = "eco.string_literal"() {value = "fnenan"} : () -> !eco.value
    "eco.dbg"(%v112, %v111) {arg_type_ids = array<i64: 4, 3>} : (!eco.value, i1) -> ()
    %v113 = "arith.constant"() <{value = 2.0 : f64}> : () -> f64
    %v114 = "arith.constant"() <{value = 2.0 : f64}> : () -> f64
    %v115 = "eco.float.ge"(%v113, %v114) : (f64, f64) -> i1
    %v116 = "eco.string_literal"() {value = "fge"} : () -> !eco.value
    "eco.dbg"(%v116, %v115) {arg_type_ids = array<i64: 4, 3>} : (!eco.value, i1) -> ()
    %v117 = "arith.constant"() <{value = 97 : i32}> : () -> i32
    %v118 = "arith.constant"() <{value = 98 : i32}> : () -> i32
    %v119 = "eco.char.lt"(%v117, %v118) : (i32, i32) -> i1
    %v120 = "eco.string_literal"() {value = "clt"} : () -> !eco.value
    "eco.dbg"(%v120, %v119) {arg_type_ids = array<i64: 4, 3>} : (!eco.value, i1) -> ()
    %v121 = "arith.constant"() <{value = 97 : i32}> : () -> i32
    %v122 = "arith.constant"() <{value = 98 : i32}> : () -> i32
    %v123 = "eco.char.eq"(%v121, %v122) : (i32, i32) -> i1
    %v124 = "eco.string_literal"() {value = "ceq"} : () -> !eco.value
    "eco.dbg"(%v124, %v123) {arg_type_ids = array<i64: 4, 3>} : (!eco.value, i1) -> ()
    %v125 = "arith.constant"() <{value = 0.1 : f64}> : () -> f64
    %v126 = "arith.constant"() <{value = 0.2 : f64}> : () -> f64
    %v127 = "eco.float.add"(%v125, %v126) : (f64, f64) -> f64
    %v128 = "eco.string_literal"() {value = "fadd"} : () -> !eco.value
    "eco.dbg"(%v128, %v127) {arg_type_ids = array<i64: 4, 1>} : (!eco.value, f64) -> ()
    %v129 = "arith.constant"() <{value = 1.0 : f64}> : () -> f64
    %v130 = "arith.constant"() <{value = 0.0 : f64}> : () -> f64
    %v131 = "eco.float.div"(%v129, %v130) : (f64, f64) -> f64
    %v132 = "eco.string_literal"() {value = "fdiv0"} : () -> !eco.value
    "eco.dbg"(%v132, %v131) {arg_type_ids = array<i64: 4, 1>} : (!eco.value, f64) -> ()
    %v133 = "arith.constant"() <{value = 1.0 : f64}> : () -> f64
    %v134 = "arith.constant"() <{value = 0x7FF8000000000000 : f64}> : () -> f64
    %v135 = "eco.float.pow"(%v133, %v134) : (f64, f64) -> f64
    %v136 = "eco.string_literal"() {value = "fpow1nan"} : () -> !eco.value
    "eco.dbg"(%v136, %v135) {arg_type_ids = array<i64: 4, 1>} : (!eco.value, f64) -> ()
    %v137 = "arith.constant"() <{value = 1.0 : f64}> : () -> f64
    %v138 = "arith.constant"() <{value = 1.0 : f64}> : () -> f64
    %v139 = "eco.float.atan2"(%v137, %v138) : (f64, f64) -> f64
    %v140 = "eco.string_literal"() {value = "atan2"} : () -> !eco.value
    "eco.dbg"(%v140, %v139) {arg_type_ids = array<i64: 4, 1>} : (!eco.value, f64) -> ()
    %v141 = "arith.constant"() <{value = 2.5 : f64}> : () -> f64
    %v142 = "eco.float.round"(%v141) : (f64) -> i64
    %v143 = "eco.string_literal"() {value = "round"} : () -> !eco.value
    "eco.dbg"(%v143, %v142) {arg_type_ids = array<i64: 4, 0>} : (!eco.value, i64) -> ()
    %v144 = "arith.constant"() <{value = -2.5 : f64}> : () -> f64
    %v145 = "eco.float.round"(%v144) : (f64) -> i64
    %v146 = "eco.string_literal"() {value = "roundneg"} : () -> !eco.value
    "eco.dbg"(%v146, %v145) {arg_type_ids = array<i64: 4, 0>} : (!eco.value, i64) -> ()
    %v147 = "arith.constant"() <{value = -0.5 : f64}> : () -> f64
    %v148 = "eco.float.floor"(%v147) : (f64) -> i64
    %v149 = "eco.string_literal"() {value = "floor"} : () -> !eco.value
    "eco.dbg"(%v149, %v148) {arg_type_ids = array<i64: 4, 0>} : (!eco.value, i64) -> ()
    %v150 = "arith.constant"() <{value = 0.2 : f64}> : () -> f64
    %v151 = "eco.float.ceiling"(%v150) : (f64) -> i64
    %v152 = "eco.string_literal"() {value = "ceiling"} : () -> !eco.value
    "eco.dbg"(%v152, %v151) {arg_type_ids = array<i64: 4, 0>} : (!eco.value, i64) -> ()
    %v153 = "arith.constant"() <{value = -1.7 : f64}> : () -> f64
    %v154 = "eco.float.truncate"(%v153) : (f64) -> i64
    %v155 = "eco.string_literal"() {value = "truncate"} : () -> !eco.value
    "eco.dbg"(%v155, %v154) {arg_type_ids = array<i64: 4, 0>} : (!eco.value, i64) -> ()
    %v156 = "arith.constant"() <{value = 0x7FF8000000000000 : f64}> : () -> f64
    %v157 = "eco.float.round"(%v156) : (f64) -> i64
    %v158 = "eco.string_literal"() {value = "roundnan"} : () -> !eco.value
    "eco.dbg"(%v158, %v157) {arg_type_ids = array<i64: 4, 0>} : (!eco.value, i64) -> ()
    %v159 = "arith.constant"() <{value = 1.0e300 : f64}> : () -> f64
    %v160 = "eco.float.truncate"(%v159) : (f64) -> i64
    %v161 = "eco.string_literal"() {value = "truncbig"} : () -> !eco.value
    "eco.dbg"(%v161, %v160) {arg_type_ids = array<i64: 4, 0>} : (!eco.value, i64) -> ()
    %v162 = "arith.constant"() <{value = -0.0 : f64}> : () -> f64
    %v163 = "arith.constant"() <{value = 0.0 : f64}> : () -> f64
    %v164 = "eco.float.min"(%v162, %v163) : (f64, f64) -> f64
    %v165 = "arith.constant"() <{value = 1.0 : f64}> : () -> f64
    %v166 = "eco.float.div"(%v165, %v164) : (f64, f64) -> f64
    %v167 = "eco.string_literal"() {value = "fmin"} : () -> !eco.value
    "eco.dbg"(%v167, %v166) {arg_type_ids = array<i64: 4, 1>} : (!eco.value, f64) -> ()
    %v168 = "arith.constant"() <{value = -0.0 : f64}> : () -> f64
    %v169 = "arith.constant"() <{value = 0.0 : f64}> : () -> f64
    %v170 = "eco.float.max"(%v168, %v169) : (f64, f64) -> f64
    %v171 = "arith.constant"() <{value = 1.0 : f64}> : () -> f64
    %v172 = "eco.float.div"(%v171, %v170) : (f64, f64) -> f64
    %v173 = "eco.string_literal"() {value = "fmax"} : () -> !eco.value
    "eco.dbg"(%v173, %v172) {arg_type_ids = array<i64: 4, 1>} : (!eco.value, f64) -> ()
    %v174 = "arith.constant"() <{value = 0.0 : f64}> : () -> f64
    %v175 = "eco.float.negate"(%v174) : (f64) -> f64
    %v176 = "arith.constant"() <{value = 1.0 : f64}> : () -> f64
    %v177 = "eco.float.div"(%v176, %v175) : (f64, f64) -> f64
    %v178 = "eco.string_literal"() {value = "fneg"} : () -> !eco.value
    "eco.dbg"(%v178, %v177) {arg_type_ids = array<i64: 4, 1>} : (!eco.value, f64) -> ()
    %v179 = "arith.constant"() <{value = 2.0 : f64}> : () -> f64
    %v180 = "eco.float.sqrt"(%v179) : (f64) -> f64
    %v181 = "eco.string_literal"() {value = "sqrt"} : () -> !eco.value
    "eco.dbg"(%v181, %v180) {arg_type_ids = array<i64: 4, 1>} : (!eco.value, f64) -> ()
    %v182 = "arith.constant"() <{value = 0.0 : f64}> : () -> f64
    %v183 = "eco.float.tan"(%v182) : (f64) -> f64
    %v184 = "eco.string_literal"() {value = "tan"} : () -> !eco.value
    "eco.dbg"(%v184, %v183) {arg_type_ids = array<i64: 4, 1>} : (!eco.value, f64) -> ()
    %v185 = "arith.constant"() <{value = 0x7FF8000000000000 : f64}> : () -> f64
    %v186 = "eco.float.isNaN"(%v185) : (f64) -> i1
    %v187 = "eco.string_literal"() {value = "isnan"} : () -> !eco.value
    "eco.dbg"(%v187, %v186) {arg_type_ids = array<i64: 4, 3>} : (!eco.value, i1) -> ()
    %v188 = "arith.constant"() <{value = 3 : i64}> : () -> i64
    %v189 = "eco.int.toFloat"(%v188) : (i64) -> f64
    %v190 = "eco.string_literal"() {value = "tofloat"} : () -> !eco.value
    "eco.dbg"(%v190, %v189) {arg_type_ids = array<i64: 4, 1>} : (!eco.value, f64) -> ()
    %v191 = "arith.constant"() <{value = 97 : i64}> : () -> i64
    %v192 = "eco.char.fromInt"(%v191) : (i64) -> i32
    %v193 = "eco.string_literal"() {value = "fromint"} : () -> !eco.value
    "eco.dbg"(%v193, %v192) {arg_type_ids = array<i64: 4, 2>} : (!eco.value, i32) -> ()
    %v194 = "arith.constant"() <{value = 122 : i32}> : () -> i32
    %v195 = "eco.char.toInt"(%v194) : (i32) -> i64
    %v196 = "eco.string_literal"() {value = "toint"} : () -> !eco.value
    "eco.dbg"(%v196, %v195) {arg_type_ids = array<i64: 4, 0>} : (!eco.value, i64) -> ()
    %v197 = "arith.constant"() <{value = 1114112 : i64}> : () -> i64
    %v198 = "eco.char.fromInt"(%v197) : (i64) -> i32
    %v199 = "eco.char.toInt"(%v198) : (i32) -> i64
    %v200 = "eco.string_literal"() {value = "fromintbad"} : () -> !eco.value
    "eco.dbg"(%v200, %v199) {arg_type_ids = array<i64: 4, 0>} : (!eco.value, i64) -> ()
    %v201 = "arith.constant"() <{value = 1 : i64}> : () -> i64
    %v202 = "arith.constant"() <{value = 2 : i64}> : () -> i64
    %v203 = "eco.int.cmp_order"(%v201, %v202) : (i64, i64) -> !eco.value
    %v204 = "eco.string_literal"() {value = "icmp"} : () -> !eco.value
    "eco.dbg"(%v204, %v203) {arg_type_ids = array<i64: 4, 9>} : (!eco.value, !eco.value) -> ()
    %v205 = "arith.constant"() <{value = 0x7FF8000000000000 : f64}> : () -> f64
    %v206 = "arith.constant"() <{value = 1.0 : f64}> : () -> f64
    %v207 = "eco.float.cmp_order"(%v205, %v206) : (f64, f64) -> !eco.value
    %v208 = "eco.string_literal"() {value = "fcmpnan"} : () -> !eco.value
    "eco.dbg"(%v208, %v207) {arg_type_ids = array<i64: 4, 9>} : (!eco.value, !eco.value) -> ()
    %v209 = "arith.constant"() <{value = 98 : i32}> : () -> i32
    %v210 = "arith.constant"() <{value = 98 : i32}> : () -> i32
    %v211 = "eco.char.cmp_order"(%v209, %v210) : (i32, i32) -> !eco.value
    %v212 = "eco.string_literal"() {value = "ccmp"} : () -> !eco.value
    "eco.dbg"(%v212, %v211) {arg_type_ids = array<i64: 4, 9>} : (!eco.value, !eco.value) -> ()
    %v213 = "arith.constant"() <{value = true}> : () -> i1
    %v214 = "arith.constant"() <{value = false}> : () -> i1
    %v215 = "eco.bool.xor"(%v213, %v214) : (i1, i1) -> i1
    %v216 = "eco.string_literal"() {value = "bxor"} : () -> !eco.value
    "eco.dbg"(%v216, %v215) {arg_type_ids = array<i64: 4, 3>} : (!eco.value, i1) -> ()
    %v217 = "eco.bool.and"(%v213, %v214) : (i1, i1) -> i1
    %v218 = "eco.string_literal"() {value = "band"} : () -> !eco.value
    "eco.dbg"(%v218, %v217) {arg_type_ids = array<i64: 4, 3>} : (!eco.value, i1) -> ()
    %v219 = "eco.bool.not"(%v214) : (i1) -> i1
    %v220 = "eco.string_literal"() {value = "bnot"} : () -> !eco.value
    "eco.dbg"(%v220, %v219) {arg_type_ids = array<i64: 4, 3>} : (!eco.value, i1) -> ()
    %v221 = "arith.constant"() <{value = -1 : i32}> : () -> i32
    %v222 = "arith.constant"() <{value = 1 : i32}> : () -> i32
    %v223 = "arith.cmpi"(%v221, %v222) {predicate = 6 : i64} : (i32, i32) -> i1
    %v224 = "eco.string_literal"() {value = "ult"} : () -> !eco.value
    "eco.dbg"(%v224, %v223) {arg_type_ids = array<i64: 4, 3>} : (!eco.value, i1) -> ()
    %v225 = "arith.constant"() <{value = -1 : i64}> : () -> i64
    %v226 = "arith.constant"() <{value = 1 : i64}> : () -> i64
    %v227 = "arith.cmpi"(%v225, %v226) {predicate = 2 : i64} : (i64, i64) -> i1
    %v228 = "eco.string_literal"() {value = "slt"} : () -> !eco.value
    "eco.dbg"(%v228, %v227) {arg_type_ids = array<i64: 4, 3>} : (!eco.value, i1) -> ()
    %v229 = "arith.constant"() <{value = 1 : i64}> : () -> i64
    %v230 = "arith.constant"() <{value = 2 : i64}> : () -> i64
    %v231 = "arith.select"(%v213, %v229, %v230) : (i1, i64, i64) -> i64
    %v232 = "eco.string_literal"() {value = "select"} : () -> !eco.value
    "eco.dbg"(%v232, %v231) {arg_type_ids = array<i64: 4, 0>} : (!eco.value, i64) -> ()
    %v233 = "arith.constant"() <{value = 5 : i64}> : () -> i64
    %v234 = "arith.constant"() <{value = 6 : i64}> : () -> i64
    %v235 = "arith.addi"(%v233, %v234) : (i64, i64) -> i64
    %v236 = "eco.string_literal"() {value = "addi"} : () -> !eco.value
    "eco.dbg"(%v236, %v235) {arg_type_ids = array<i64: 4, 0>} : (!eco.value, i64) -> ()
    %v237 = "arith.extui"(%v213) : (i1) -> i64
    %v238 = "eco.string_literal"() {value = "extui"} : () -> !eco.value
    "eco.dbg"(%v238, %v237) {arg_type_ids = array<i64: 4, 0>} : (!eco.value, i64) -> ()
    %v239 = "arith.extsi"(%v213) : (i1) -> i64
    %v240 = "eco.string_literal"() {value = "extsi"} : () -> !eco.value
    "eco.dbg"(%v240, %v239) {arg_type_ids = array<i64: 4, 0>} : (!eco.value, i64) -> ()
    %v241 = "arith.constant"() <{value = -1 : i32}> : () -> i32
    %v242 = "arith.extui"(%v241) : (i32) -> i64
    %v243 = "eco.string_literal"() {value = "extui32"} : () -> !eco.value
    "eco.dbg"(%v243, %v242) {arg_type_ids = array<i64: 4, 0>} : (!eco.value, i64) -> ()
    %v244 = "arith.constant"() <{value = 4294967297 : i64}> : () -> i64
    %v245 = "arith.trunci"(%v244) : (i64) -> i32
    %v246 = "arith.extsi"(%v245) : (i32) -> i64
    %v247 = "eco.string_literal"() {value = "trunci"} : () -> !eco.value
    "eco.dbg"(%v247, %v246) {arg_type_ids = array<i64: 4, 0>} : (!eco.value, i64) -> ()
    %v248 = "arith.constant"() <{value = 0x7FF8000000000000 : f64}> : () -> f64
    %v249 = "arith.constant"() <{value = 1.0 : f64}> : () -> f64
    %v250 = "arith.cmpf"(%v248, %v249) {predicate = 14 : i64} : (f64, f64) -> i1
    %v251 = "eco.string_literal"() {value = "cmpf_uno"} : () -> !eco.value
    "eco.dbg"(%v251, %v250) {arg_type_ids = array<i64: 4, 3>} : (!eco.value, i1) -> ()
    %v252 = "arith.constant"() <{value = 0x7FF8000000000000 : f64}> : () -> f64
    %v253 = "arith.constant"() <{value = 1.0 : f64}> : () -> f64
    %v254 = "arith.cmpf"(%v252, %v253) {predicate = 7 : i64} : (f64, f64) -> i1
    %v255 = "eco.string_literal"() {value = "cmpf_ord"} : () -> !eco.value
    "eco.dbg"(%v255, %v254) {arg_type_ids = array<i64: 4, 3>} : (!eco.value, i1) -> ()
    %v256 = "arith.constant"() <{value = 1.0 : f64}> : () -> f64
    %v257 = "arith.constant"() <{value = 2.0 : f64}> : () -> f64
    %v258 = "arith.cmpf"(%v256, %v257) {predicate = 6 : i64} : (f64, f64) -> i1
    %v259 = "eco.string_literal"() {value = "cmpf_one"} : () -> !eco.value
    "eco.dbg"(%v259, %v258) {arg_type_ids = array<i64: 4, 3>} : (!eco.value, i1) -> ()
    %v260 = "arith.constant"() <{value = 0x7FF8000000000000 : f64}> : () -> f64
    %v261 = "arith.constant"() <{value = 2.0 : f64}> : () -> f64
    %v262 = "arith.cmpf"(%v260, %v261) {predicate = 6 : i64} : (f64, f64) -> i1
    %v263 = "eco.string_literal"() {value = "cmpf_onenan"} : () -> !eco.value
    "eco.dbg"(%v263, %v262) {arg_type_ids = array<i64: 4, 3>} : (!eco.value, i1) -> ()
    %v264 = "arith.constant"() <{value = 0x7FF8000000000000 : f64}> : () -> f64
    %v265 = "arith.constant"() <{value = 2.0 : f64}> : () -> f64
    %v266 = "arith.cmpf"(%v264, %v265) {predicate = 8 : i64} : (f64, f64) -> i1
    %v267 = "eco.string_literal"() {value = "cmpf_ueq"} : () -> !eco.value
    "eco.dbg"(%v267, %v266) {arg_type_ids = array<i64: 4, 3>} : (!eco.value, i1) -> ()
    %v268 = "arith.constant"() <{value = 0x7FF8000000000000 : f64}> : () -> f64
    %v269 = "arith.constant"() <{value = 0x7FF8000000000000 : f64}> : () -> f64
    %v270 = "arith.cmpf"(%v268, %v269) {predicate = 1 : i64} : (f64, f64) -> i1
    %v271 = "eco.string_literal"() {value = "cmpf_oeq"} : () -> !eco.value
    "eco.dbg"(%v271, %v270) {arg_type_ids = array<i64: 4, 3>} : (!eco.value, i1) -> ()
    %v272 = "arith.constant"() <{value = 0x7FF8000000000000 : f64}> : () -> f64
    %v273 = "arith.constant"() <{value = 0x7FF8000000000000 : f64}> : () -> f64
    %v274 = "arith.cmpf"(%v272, %v273) {predicate = 13 : i64} : (f64, f64) -> i1
    %v275 = "eco.string_literal"() {value = "cmpf_une"} : () -> !eco.value
    "eco.dbg"(%v275, %v274) {arg_type_ids = array<i64: 4, 3>} : (!eco.value, i1) -> ()
    %v276 = "arith.constant"() <{value = 0x7FF8000000000000 : f64}> : () -> f64
    %v277 = "arith.constant"() <{value = 1.0 : f64}> : () -> f64
    %v278 = "arith.cmpf"(%v276, %v277) {predicate = 11 : i64} : (f64, f64) -> i1
    %v279 = "eco.string_literal"() {value = "cmpf_ult"} : () -> !eco.value
    "eco.dbg"(%v279, %v278) {arg_type_ids = array<i64: 4, 3>} : (!eco.value, i1) -> ()
    %v280 = "arith.constant"() <{value = -42 : i64}> : () -> i64
    %v281 = "eco.string.from_int"(%v280) : (i64) -> !eco.value
    %v282 = "eco.string_literal"() {value = "fromint_s"} : () -> !eco.value
    "eco.dbg"(%v282, %v281) {arg_type_ids = array<i64: 4, 4>} : (!eco.value, !eco.value) -> ()
    %v283 = "arith.constant"() <{value = 0.1 : f64}> : () -> f64
    %v284 = "eco.string.from_float"(%v283) : (f64) -> !eco.value
    %v285 = "eco.string_literal"() {value = "fromfloat_s"} : () -> !eco.value
    "eco.dbg"(%v285, %v284) {arg_type_ids = array<i64: 4, 4>} : (!eco.value, !eco.value) -> ()
    %v286 = "eco.constant"() {kind = 2 : i32} : () -> !eco.value
    "eco.return"(%v286) : (!eco.value) -> ()
  }) : () -> ()
  "func.func"() <{function_type = () -> (!eco.value), sym_name = "main", sym_visibility = "private"}> ({
    %v1 = "eco.call"() {callee = @scalar_main} : () -> !eco.value
    "eco.return"(%v1) : (!eco.value) -> ()
  }) : () -> ()
  "eco.type_table"() {types = [[0, 0, 0], [1, 0, 1], [2, 0, 2], [3, 0, 3], [4, 0, 4], [5, 0, 5], [6, 1, 0], [7, 2, 2, 0, 2], [8, 3, 2, 2], [9, 4, 0, 3], [10, 4, 3, 2], [11, 1, 4]], fields = [[0, 0], [1, 4], [2, 0], [3, 1], [4, 0]], ctors = [[0, 5, 0, 0], [1, 6, 0, 0], [2, 7, 0, 0], [0, 8, 4, 1], [1, 9, 0, 0]], func_args = [], strings = ["field0", "field1", "x", "y", "field0", "LT", "EQ", "GT", "Just", "Nothing"]} : () -> ()
}) : () -> ()
