// Control flow: eco.case (bool/ctor/int/chr/str, multi-result, nested), scf.while, scf.if (R1 §5).
// CHECK: int1: "one"
// CHECK: int2: "two"
// CHECK: int7: "other"
// CHECK: chr97: 1
// CHECK: chr128512: 2
// CHECK: chr98: 3
// CHECK: chr99: 0
// CHECK: str_one: 1
// CHECK: str_: 2
// CHECK: str_three: 0
// CHECK: just: Just 5
// CHECK: wd_just: 5
// CHECK: nothing: Nothing
// CHECK: wd_nothing: -1
// CHECK: sign-3: (-1,"negative")
// CHECK: sign0: (0,"zero")
// CHECK: sign9: (1,"positive")
// CHECK: sum: 5050
// CHECK: swap: 210
// CHECK: pick4: 16
// CHECK: pickm4: 4
// CHECK: tag_empty: 65533
// CHECK: tag_just: 0
// CHECK: tag_nothing: 1
// CHECK: tag_true: 1
"builtin.module"() ({
  "func.func"() <{function_type = (i64) -> !eco.value, sym_name = "classifyInt", sym_visibility = "private"}> ({
  ^bb0(%arg0: i64):
    %0 = "eco.case"(%arg0) ({
      %1 = "eco.string_literal"() {value = "one"} : () -> !eco.value
      "eco.yield"(%1) : (!eco.value) -> ()
    }, {
      %2 = "eco.string_literal"() {value = "two"} : () -> !eco.value
      "eco.yield"(%2) : (!eco.value) -> ()
    }, {
      %3 = "eco.string_literal"() {value = "other"} : () -> !eco.value
      "eco.yield"(%3) : (!eco.value) -> ()
    }) {case_kind = "int", tags = array<i64: 1, 2, 0>} : (i64) -> !eco.value
    "eco.return"(%0) : (!eco.value) -> ()
  }) : () -> ()
  "func.func"() <{function_type = (i32) -> i64, sym_name = "classifyChar", sym_visibility = "private"}> ({
  ^bb0(%arg0: i32):
    %0 = "eco.case"(%arg0) ({
      %1 = "arith.constant"() <{value = 1 : i64}> : () -> i64
      "eco.yield"(%1) : (i64) -> ()
    }, {
      %2 = "arith.constant"() <{value = 2 : i64}> : () -> i64
      "eco.yield"(%2) : (i64) -> ()
    }, {
      %3 = "arith.constant"() <{value = 3 : i64}> : () -> i64
      "eco.yield"(%3) : (i64) -> ()
    }, {
      %4 = "arith.constant"() <{value = 0 : i64}> : () -> i64
      "eco.yield"(%4) : (i64) -> ()
    }) {case_kind = "chr", tags = array<i64: 97, 128512, 98, 0>} : (i32) -> i64
    "eco.return"(%0) : (i64) -> ()
  }) : () -> ()
  "func.func"() <{function_type = (!eco.value) -> i64, sym_name = "classifyStr", sym_visibility = "private"}> ({
  ^bb0(%arg0: !eco.value):
    %0 = "eco.case"(%arg0) ({
      %1 = "arith.constant"() <{value = 1 : i64}> : () -> i64
      "eco.yield"(%1) : (i64) -> ()
    }, {
      %2 = "arith.constant"() <{value = 2 : i64}> : () -> i64
      "eco.yield"(%2) : (i64) -> ()
    }, {
      %3 = "arith.constant"() <{value = 0 : i64}> : () -> i64
      "eco.yield"(%3) : (i64) -> ()
    }) {case_kind = "str", string_patterns = ["one", ""], tags = array<i64: 0, 1, 2>} : (!eco.value) -> i64
    "eco.return"(%0) : (i64) -> ()
  }) : () -> ()
  "func.func"() <{function_type = (!eco.value) -> i64, sym_name = "withDefault", sym_visibility = "private"}> ({
  ^bb0(%arg0: !eco.value):
    %0 = "eco.case"(%arg0) ({
      %1 = "eco.project.custom"(%arg0) {field_index = 0 : i64} : (!eco.value) -> i64
      "eco.yield"(%1) : (i64) -> ()
    }, {
      %2 = "arith.constant"() <{value = -1 : i64}> : () -> i64
      "eco.yield"(%2) : (i64) -> ()
    }) {case_kind = "ctor", tags = array<i64: 0, 1>} : (!eco.value) -> i64
    "eco.return"(%0) : (i64) -> ()
  }) : () -> ()
  "func.func"() <{function_type = (i64) -> !eco.value, sym_name = "signPair", sym_visibility = "private"}> ({
  ^bb0(%arg0: i64):
    %c0 = "arith.constant"() <{value = 0 : i64}> : () -> i64
    %lt = "eco.int.lt"(%arg0, %c0) : (i64, i64) -> i1
    %r:2 = "eco.case"(%lt) ({
      %a = "arith.constant"() <{value = -1 : i64}> : () -> i64
      %b = "eco.string_literal"() {value = "negative"} : () -> !eco.value
      "eco.yield"(%a, %b) : (i64, !eco.value) -> ()
    }, {
      %eq = "eco.int.eq"(%arg0, %c0) : (i64, i64) -> i1
      %n:2 = "eco.case"(%eq) ({
        %z = "arith.constant"() <{value = 0 : i64}> : () -> i64
        %zs = "eco.string_literal"() {value = "zero"} : () -> !eco.value
        "eco.yield"(%z, %zs) : (i64, !eco.value) -> ()
      }, {
        %p = "arith.constant"() <{value = 1 : i64}> : () -> i64
        %ps = "eco.string_literal"() {value = "positive"} : () -> !eco.value
        "eco.yield"(%p, %ps) : (i64, !eco.value) -> ()
      }) {case_kind = "bool", tags = array<i64: 1, 0>} : (i1) -> (i64, !eco.value)
      "eco.yield"(%n#0, %n#1) : (i64, !eco.value) -> ()
    }) {case_kind = "bool", tags = array<i64: 1, 0>} : (i1) -> (i64, !eco.value)
    %t = "eco.construct.tuple2"(%r#0, %r#1) {unboxed_bitmap = 1 : i64} : (i64, !eco.value) -> !eco.value
    "eco.return"(%t) : (!eco.value) -> ()
  }) : () -> ()
  "func.func"() <{function_type = (i64) -> i64, sym_name = "sumTo", sym_visibility = "private"}> ({
  ^bb0(%arg0: i64):
    %f = "arith.constant"() <{value = false}> : () -> i1
    %z = "arith.constant"() <{value = 0 : i64}> : () -> i64
    %w:4 = "scf.while"(%arg0, %z, %f, %z) ({
    ^bb0(%n: i64, %acc: i64, %done: i1, %res: i64):
      %t = "arith.constant"() <{value = true}> : () -> i1
      %go = "arith.xori"(%done, %t) : (i1, i1) -> i1
      "scf.condition"(%go, %n, %acc, %done, %res) : (i1, i64, i64, i1, i64) -> ()
    }, {
    ^bb0(%n2: i64, %acc2: i64, %done2: i1, %res2: i64):
      %c0 = "arith.constant"() <{value = 0 : i64}> : () -> i64
      %le = "eco.int.le"(%n2, %c0) : (i64, i64) -> i1
      %s:4 = "eco.case"(%le) ({
        %tt = "arith.constant"() <{value = true}> : () -> i1
        "eco.yield"(%n2, %acc2, %tt, %acc2) : (i64, i64, i1, i64) -> ()
      }, {
        %c1 = "arith.constant"() <{value = 1 : i64}> : () -> i64
        %m = "eco.int.sub"(%n2, %c1) : (i64, i64) -> i64
        %a = "eco.int.add"(%acc2, %n2) : (i64, i64) -> i64
        %ff = "arith.constant"() <{value = false}> : () -> i1
        %zz = "arith.constant"() <{value = 0 : i64}> : () -> i64
        "eco.yield"(%m, %a, %ff, %zz) : (i64, i64, i1, i64) -> ()
      }) {case_kind = "bool", tags = array<i64: 1, 0>} : (i1) -> (i64, i64, i1, i64)
      "scf.yield"(%s#0, %s#1, %s#2, %s#3) : (i64, i64, i1, i64) -> ()
    }) : (i64, i64, i1, i64) -> (i64, i64, i1, i64)
    "eco.return"(%w#3) : (i64) -> ()
  }) : () -> ()
  "func.func"() <{function_type = (i64, i64) -> i64, sym_name = "swapLoop", sym_visibility = "private"}> ({
  ^bb0(%arg0: i64, %arg1: i64):
    %w:2 = "scf.while"(%arg0, %arg1) ({
    ^bb0(%a: i64, %b: i64):
      %c10 = "arith.constant"() <{value = 10 : i64}> : () -> i64
      %go = "eco.int.lt"(%a, %c10) : (i64, i64) -> i1
      "scf.condition"(%go, %b, %a) : (i1, i64, i64) -> ()
    }, {
    ^bb0(%x: i64, %y: i64):
      %c3 = "arith.constant"() <{value = 3 : i64}> : () -> i64
      %y3 = "eco.int.add"(%y, %c3) : (i64, i64) -> i64
      "scf.yield"(%y3, %x) : (i64, i64) -> ()
    }) : (i64, i64) -> (i64, i64)
    %c100 = "arith.constant"() <{value = 100 : i64}> : () -> i64
    %h = "eco.int.mul"(%w#0, %c100) : (i64, i64) -> i64
    %r = "eco.int.add"(%h, %w#1) : (i64, i64) -> i64
    "eco.return"(%r) : (i64) -> ()
  }) : () -> ()
  "func.func"() <{function_type = (i64) -> i64, sym_name = "pick", sym_visibility = "private"}> ({
  ^bb0(%arg0: i64):
    %c0 = "arith.constant"() <{value = 0 : i64}> : () -> i64
    %gt = "eco.int.gt"(%arg0, %c0) : (i64, i64) -> i1
    %r = "scf.if"(%gt) ({
      %a = "eco.int.mul"(%arg0, %arg0) : (i64, i64) -> i64
      "scf.yield"(%a) : (i64) -> ()
    }, {
      %b = "eco.int.negate"(%arg0) : (i64) -> i64
      "scf.yield"(%b) : (i64) -> ()
    }) : (i1) -> i64
    "eco.return"(%r) : (i64) -> ()
  }) : () -> ()
  "func.func"() <{function_type = () -> (!eco.value), sym_name = "control_main", sym_visibility = "private"}> ({
    %v1 = "arith.constant"() <{value = 1 : i64}> : () -> i64
    %v2 = "eco.call"(%v1) {callee = @classifyInt} : (i64) -> !eco.value
    %v3 = "eco.string_literal"() {value = "int1"} : () -> !eco.value
    "eco.dbg"(%v3, %v2) {arg_type_ids = array<i64: 4, 4>} : (!eco.value, !eco.value) -> ()
    %v4 = "arith.constant"() <{value = 2 : i64}> : () -> i64
    %v5 = "eco.call"(%v4) {callee = @classifyInt} : (i64) -> !eco.value
    %v6 = "eco.string_literal"() {value = "int2"} : () -> !eco.value
    "eco.dbg"(%v6, %v5) {arg_type_ids = array<i64: 4, 4>} : (!eco.value, !eco.value) -> ()
    %v7 = "arith.constant"() <{value = 7 : i64}> : () -> i64
    %v8 = "eco.call"(%v7) {callee = @classifyInt} : (i64) -> !eco.value
    %v9 = "eco.string_literal"() {value = "int7"} : () -> !eco.value
    "eco.dbg"(%v9, %v8) {arg_type_ids = array<i64: 4, 4>} : (!eco.value, !eco.value) -> ()
    %v10 = "arith.constant"() <{value = 97 : i32}> : () -> i32
    %v11 = "eco.call"(%v10) {callee = @classifyChar} : (i32) -> i64
    %v12 = "eco.string_literal"() {value = "chr97"} : () -> !eco.value
    "eco.dbg"(%v12, %v11) {arg_type_ids = array<i64: 4, 0>} : (!eco.value, i64) -> ()
    %v13 = "arith.constant"() <{value = 128512 : i32}> : () -> i32
    %v14 = "eco.call"(%v13) {callee = @classifyChar} : (i32) -> i64
    %v15 = "eco.string_literal"() {value = "chr128512"} : () -> !eco.value
    "eco.dbg"(%v15, %v14) {arg_type_ids = array<i64: 4, 0>} : (!eco.value, i64) -> ()
    %v16 = "arith.constant"() <{value = 98 : i32}> : () -> i32
    %v17 = "eco.call"(%v16) {callee = @classifyChar} : (i32) -> i64
    %v18 = "eco.string_literal"() {value = "chr98"} : () -> !eco.value
    "eco.dbg"(%v18, %v17) {arg_type_ids = array<i64: 4, 0>} : (!eco.value, i64) -> ()
    %v19 = "arith.constant"() <{value = 99 : i32}> : () -> i32
    %v20 = "eco.call"(%v19) {callee = @classifyChar} : (i32) -> i64
    %v21 = "eco.string_literal"() {value = "chr99"} : () -> !eco.value
    "eco.dbg"(%v21, %v20) {arg_type_ids = array<i64: 4, 0>} : (!eco.value, i64) -> ()
    %v22 = "eco.string_literal"() {value = "one"} : () -> !eco.value
    %v23 = "eco.call"(%v22) {callee = @classifyStr} : (!eco.value) -> i64
    %v24 = "eco.string_literal"() {value = "str_one"} : () -> !eco.value
    "eco.dbg"(%v24, %v23) {arg_type_ids = array<i64: 4, 0>} : (!eco.value, i64) -> ()
    %v25 = "eco.constant"() {kind = 2 : i32} : () -> !eco.value
    %v26 = "eco.call"(%v25) {callee = @classifyStr} : (!eco.value) -> i64
    %v27 = "eco.string_literal"() {value = "str_"} : () -> !eco.value
    "eco.dbg"(%v27, %v26) {arg_type_ids = array<i64: 4, 0>} : (!eco.value, i64) -> ()
    %v28 = "eco.string_literal"() {value = "three"} : () -> !eco.value
    %v29 = "eco.call"(%v28) {callee = @classifyStr} : (!eco.value) -> i64
    %v30 = "eco.string_literal"() {value = "str_three"} : () -> !eco.value
    "eco.dbg"(%v30, %v29) {arg_type_ids = array<i64: 4, 0>} : (!eco.value, i64) -> ()
    %v31 = "arith.constant"() <{value = 5 : i64}> : () -> i64
    %v32 = "eco.construct.custom"(%v31) {constructor = "Just", size = 1 : i64, slot_kinds = array<i8: 1>, tag = 0 : i64} : (i64) -> !eco.value
    %v33 = "eco.string_literal"() {value = "just"} : () -> !eco.value
    "eco.dbg"(%v33, %v32) {arg_type_ids = array<i64: 4, 10>} : (!eco.value, !eco.value) -> ()
    %v34 = "eco.call"(%v32) {callee = @withDefault} : (!eco.value) -> i64
    %v35 = "eco.string_literal"() {value = "wd_just"} : () -> !eco.value
    "eco.dbg"(%v35, %v34) {arg_type_ids = array<i64: 4, 0>} : (!eco.value, i64) -> ()
    %v36 = "eco.constant.null_cons"() {tag = 1 : i64} : () -> !eco.value
    %v37 = "eco.string_literal"() {value = "nothing"} : () -> !eco.value
    "eco.dbg"(%v37, %v36) {arg_type_ids = array<i64: 4, 10>} : (!eco.value, !eco.value) -> ()
    %v38 = "eco.call"(%v36) {callee = @withDefault} : (!eco.value) -> i64
    %v39 = "eco.string_literal"() {value = "wd_nothing"} : () -> !eco.value
    "eco.dbg"(%v39, %v38) {arg_type_ids = array<i64: 4, 0>} : (!eco.value, i64) -> ()
    %v40 = "arith.constant"() <{value = -3 : i64}> : () -> i64
    %v41 = "eco.call"(%v40) {callee = @signPair} : (i64) -> !eco.value
    %v42 = "eco.string_literal"() {value = "sign-3"} : () -> !eco.value
    "eco.dbg"(%v42, %v41) {arg_type_ids = array<i64: 4, 7>} : (!eco.value, !eco.value) -> ()
    %v43 = "arith.constant"() <{value = 0 : i64}> : () -> i64
    %v44 = "eco.call"(%v43) {callee = @signPair} : (i64) -> !eco.value
    %v45 = "eco.string_literal"() {value = "sign0"} : () -> !eco.value
    "eco.dbg"(%v45, %v44) {arg_type_ids = array<i64: 4, 7>} : (!eco.value, !eco.value) -> ()
    %v46 = "arith.constant"() <{value = 9 : i64}> : () -> i64
    %v47 = "eco.call"(%v46) {callee = @signPair} : (i64) -> !eco.value
    %v48 = "eco.string_literal"() {value = "sign9"} : () -> !eco.value
    "eco.dbg"(%v48, %v47) {arg_type_ids = array<i64: 4, 7>} : (!eco.value, !eco.value) -> ()
    %v49 = "arith.constant"() <{value = 100 : i64}> : () -> i64
    %v50 = "eco.call"(%v49) {callee = @sumTo} : (i64) -> i64
    %v51 = "eco.string_literal"() {value = "sum"} : () -> !eco.value
    "eco.dbg"(%v51, %v50) {arg_type_ids = array<i64: 4, 0>} : (!eco.value, i64) -> ()
    %v52 = "arith.constant"() <{value = 1 : i64}> : () -> i64
    %v53 = "arith.constant"() <{value = 2 : i64}> : () -> i64
    %v54 = "eco.call"(%v52, %v53) {callee = @swapLoop} : (i64, i64) -> i64
    %v55 = "eco.string_literal"() {value = "swap"} : () -> !eco.value
    "eco.dbg"(%v55, %v54) {arg_type_ids = array<i64: 4, 0>} : (!eco.value, i64) -> ()
    %v56 = "arith.constant"() <{value = 4 : i64}> : () -> i64
    %v57 = "eco.call"(%v56) {callee = @pick} : (i64) -> i64
    %v58 = "eco.string_literal"() {value = "pick4"} : () -> !eco.value
    "eco.dbg"(%v58, %v57) {arg_type_ids = array<i64: 4, 0>} : (!eco.value, i64) -> ()
    %v59 = "arith.constant"() <{value = -4 : i64}> : () -> i64
    %v60 = "eco.call"(%v59) {callee = @pick} : (i64) -> i64
    %v61 = "eco.string_literal"() {value = "pickm4"} : () -> !eco.value
    "eco.dbg"(%v61, %v60) {arg_type_ids = array<i64: 4, 0>} : (!eco.value, i64) -> ()
    %v62 = "eco.constant"() {kind = 2 : i32} : () -> !eco.value
    %v63 = "eco.get_tag"(%v62) : (!eco.value) -> i32
    %v64 = "arith.extsi"(%v63) : (i32) -> i64
    %v65 = "eco.string_literal"() {value = "tag_empty"} : () -> !eco.value
    "eco.dbg"(%v65, %v64) {arg_type_ids = array<i64: 4, 0>} : (!eco.value, i64) -> ()
    %v66 = "eco.get_tag"(%v32) : (!eco.value) -> i32
    %v67 = "arith.extsi"(%v66) : (i32) -> i64
    %v68 = "eco.string_literal"() {value = "tag_just"} : () -> !eco.value
    "eco.dbg"(%v68, %v67) {arg_type_ids = array<i64: 4, 0>} : (!eco.value, i64) -> ()
    %v69 = "eco.get_tag"(%v36) : (!eco.value) -> i32
    %v70 = "arith.extsi"(%v69) : (i32) -> i64
    %v71 = "eco.string_literal"() {value = "tag_nothing"} : () -> !eco.value
    "eco.dbg"(%v71, %v70) {arg_type_ids = array<i64: 4, 0>} : (!eco.value, i64) -> ()
    %v72 = "arith.constant"() <{value = true}> : () -> i1
    %v73 = "eco.box"(%v72) : (i1) -> !eco.value
    %v74 = "eco.get_tag"(%v73) : (!eco.value) -> i32
    %v75 = "arith.extsi"(%v74) : (i32) -> i64
    %v76 = "eco.string_literal"() {value = "tag_true"} : () -> !eco.value
    "eco.dbg"(%v76, %v75) {arg_type_ids = array<i64: 4, 0>} : (!eco.value, i64) -> ()
    %v77 = "eco.constant"() {kind = 2 : i32} : () -> !eco.value
    "eco.return"(%v77) : (!eco.value) -> ()
  }) : () -> ()
  "func.func"() <{function_type = () -> (!eco.value), sym_name = "main", sym_visibility = "private"}> ({
    %v1 = "eco.call"() {callee = @control_main} : () -> !eco.value
    "eco.return"(%v1) : (!eco.value) -> ()
  }) : () -> ()
  "eco.type_table"() {types = [[0, 0, 0], [1, 0, 1], [2, 0, 2], [3, 0, 3], [4, 0, 4], [5, 0, 5], [6, 1, 0], [7, 2, 2, 0, 2], [8, 3, 2, 2], [9, 4, 0, 3], [10, 4, 3, 2], [11, 1, 4]], fields = [[0, 0], [1, 4], [2, 0], [3, 1], [4, 0]], ctors = [[0, 5, 0, 0], [1, 6, 0, 0], [2, 7, 0, 0], [0, 8, 4, 1], [1, 9, 0, 0]], func_args = [], strings = ["field0", "field1", "x", "y", "field0", "LT", "EQ", "GT", "Just", "Nothing"]} : () -> ()
}) : () -> ()
