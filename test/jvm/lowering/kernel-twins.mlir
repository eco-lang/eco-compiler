// Kernel twins at run time (design_docs/jvm-backend/closures-and-calls.md §14): String.foldl/foldr with Int,
// Float and Char accumulators, FNV.hash of an Int, a Float and a Char, JsArray.unsafeGet_Int read as a
// Float (unboxed, and logged boxed with a Float type id), JsArray.foldl/foldr with a Float accumulator, FNV.value of a Hashed Int; and a box with a
// second use (no twin). run-lowering-tests.sh lowers it with the runtime jar's twin table and without
// one (--kernel-twins none): the output must be the same; test/jvm/dialect/kernel-twins-run.mlir
// checks that the twins are selected.
// CHECK: string_foldl_J: 274042638522645
// CHECK: string_foldl_D: 222.27978515625
// CHECK: string_foldl_C: ' '
// CHECK: string_foldr_J: 286282914929685
// CHECK: string_foldr_D: 196.17041015625
// CHECK: string_foldr_C: ' '
// CHECK: hash_J: 263071662
// CHECK: hash_D: 2471056317
// CHECK: hash_C: 2125544037
// CHECK: hash_shared: 263071662
// CHECK: [eco.dbg] 7
// CHECK: unsafeGet_D: 1.5
// CHECK: unsafeGet_dbg: 1.5
// CHECK: array_foldl_D: 332.75
// CHECK: array_foldr_D: 516.75
"builtin.module"() ({
  "func.func"() <{function_type = (!eco.value, !eco.value, !eco.value) -> !eco.value, sym_name = "Elm_Kernel_String_foldl", sym_visibility = "private"}> ({
  ^bb0(%a0: !eco.value, %a1: !eco.value, %a2: !eco.value):
    %z = "eco.constant"() {kind = 2 : i32} : () -> !eco.value
    "eco.return"(%z) : (!eco.value) -> ()
  }) {is_kernel = true} : () -> ()
  "func.func"() <{function_type = (!eco.value, !eco.value, !eco.value) -> !eco.value, sym_name = "Elm_Kernel_String_foldr", sym_visibility = "private"}> ({
  ^bb0(%a0: !eco.value, %a1: !eco.value, %a2: !eco.value):
    %z = "eco.constant"() {kind = 2 : i32} : () -> !eco.value
    "eco.return"(%z) : (!eco.value) -> ()
  }) {is_kernel = true} : () -> ()
  "func.func"() <{function_type = (!eco.value) -> i64, sym_name = "Eco_Kernel_FNV_hash", sym_visibility = "private"}> ({
  ^bb0(%a0: !eco.value):
    %z = "arith.constant"() <{value = 0 : i64}> : () -> i64
    "eco.return"(%z) : (i64) -> ()
  }) {is_kernel = true} : () -> ()
  "func.func"() <{function_type = (i64, i64, !eco.value) -> !eco.value, sym_name = "Elm_Kernel_JsArray_initialize_Int_Float", sym_visibility = "private"}> ({
  ^bb0(%a0: i64, %a1: i64, %a2: !eco.value):
    %z = "eco.constant"() {kind = 2 : i32} : () -> !eco.value
    "eco.return"(%z) : (!eco.value) -> ()
  }) {is_kernel = true} : () -> ()
  "func.func"() <{function_type = (i64, !eco.value) -> !eco.value, sym_name = "Elm_Kernel_JsArray_unsafeGet_Int", sym_visibility = "private"}> ({
  ^bb0(%a0: i64, %a1: !eco.value):
    %z = "eco.constant"() {kind = 2 : i32} : () -> !eco.value
    "eco.return"(%z) : (!eco.value) -> ()
  }) {is_kernel = true} : () -> ()
  "func.func"() <{function_type = (!eco.value, !eco.value, !eco.value) -> !eco.value, sym_name = "Elm_Kernel_JsArray_foldl", sym_visibility = "private"}> ({
  ^bb0(%a0: !eco.value, %a1: !eco.value, %a2: !eco.value):
    %z = "eco.constant"() {kind = 2 : i32} : () -> !eco.value
    "eco.return"(%z) : (!eco.value) -> ()
  }) {is_kernel = true} : () -> ()
  "func.func"() <{function_type = (!eco.value, !eco.value, !eco.value) -> !eco.value, sym_name = "Elm_Kernel_JsArray_foldr", sym_visibility = "private"}> ({
  ^bb0(%a0: !eco.value, %a1: !eco.value, %a2: !eco.value):
    %z = "eco.constant"() {kind = 2 : i32} : () -> !eco.value
    "eco.return"(%z) : (!eco.value) -> ()
  }) {is_kernel = true} : () -> ()
  "func.func"() <{function_type = (i32, i64) -> i64, sym_name = "stepJ", sym_visibility = "private"}> ({
  ^bb0(%c: i32, %acc: i64):
    %k = "arith.constant"() <{value = 31 : i64}> : () -> i64
    %m = "eco.int.mul"(%acc, %k) : (i64, i64) -> i64
    %ci = "eco.char.toInt"(%c) : (i32) -> i64
    %r = "eco.int.add"(%m, %ci) : (i64, i64) -> i64
    "eco.return"(%r) : (i64) -> ()
  }) : () -> ()
  "func.func"() <{function_type = (i32, f64) -> f64, sym_name = "stepD", sym_visibility = "private"}> ({
  ^bb0(%c: i32, %acc: f64):
    %h = "arith.constant"() <{value = 0.5 : f64}> : () -> f64
    %m = "eco.float.mul"(%acc, %h) : (f64, f64) -> f64
    %ci = "eco.char.toInt"(%c) : (i32) -> i64
    %cf = "eco.int.toFloat"(%ci) : (i64) -> f64
    %r = "eco.float.add"(%m, %cf) : (f64, f64) -> f64
    "eco.return"(%r) : (f64) -> ()
  }) : () -> ()
  "func.func"() <{function_type = (i32, i32) -> i32, sym_name = "stepC", sym_visibility = "private"}> ({
  ^bb0(%c: i32, %acc: i32):
    %ci = "eco.char.toInt"(%c) : (i32) -> i64
    %ai = "eco.char.toInt"(%acc) : (i32) -> i64
    %lt = "eco.int.lt"(%ci, %ai) : (i64, i64) -> i1
    %r = "eco.case"(%lt) ({
      "eco.yield"(%c) : (i32) -> ()
    }, {
      "eco.yield"(%acc) : (i32) -> ()
    }) {case_kind = "bool", tags = array<i64: 1, 0>} : (i1) -> i32
    "eco.return"(%r) : (i32) -> ()
  }) : () -> ()
  "func.func"() <{function_type = (i64) -> f64, sym_name = "half", sym_visibility = "private"}> ({
  ^bb0(%j: i64):
    %f = "eco.int.toFloat"(%j) : (i64) -> f64
    %h = "arith.constant"() <{value = 2.0 : f64}> : () -> f64
    %r = "eco.float.div"(%f, %h) : (f64, f64) -> f64
    "eco.return"(%r) : (f64) -> ()
  }) : () -> ()
  "func.func"() <{function_type = (f64, f64) -> f64, sym_name = "addF", sym_visibility = "private"}> ({
  ^bb0(%x: f64, %acc: f64):
    %t = "arith.constant"() <{value = 3.0 : f64}> : () -> f64
    %m = "eco.float.mul"(%acc, %t) : (f64, f64) -> f64
    %r = "eco.float.add"(%m, %x) : (f64, f64) -> f64
    "eco.return"(%r) : (f64) -> ()
  }) : () -> ()
  "func.func"() <{function_type = () -> !eco.value, sym_name = "main", sym_visibility = "private"}> ({
    %s = "eco.string_literal"() {value = "eco twins"} : () -> !eco.value
    %sj = "eco.papCreate"() {arity = 2 : i64, function = @stepJ, num_captured = 0 : i64} : () -> !eco.value
    %sd = "eco.papCreate"() {arity = 2 : i64, function = @stepD, num_captured = 0 : i64} : () -> !eco.value
    %sc = "eco.papCreate"() {arity = 2 : i64, function = @stepC, num_captured = 0 : i64} : () -> !eco.value
    %j7 = "arith.constant"() <{value = 7 : i64}> : () -> i64
    %d1 = "arith.constant"() <{value = 1.25 : f64}> : () -> f64
    %cz = "arith.constant"() <{value = 122 : i32}> : () -> i32
    %b1 = "eco.box"(%j7) : (i64) -> !eco.value
    %r1 = "eco.call"(%sj, %b1, %s) {callee = @Elm_Kernel_String_foldl} : (!eco.value, !eco.value, !eco.value) -> !eco.value
    %u1 = "eco.unbox"(%r1) : (!eco.value) -> i64
    %l_string_foldl_J = "eco.string_literal"() {value = "string_foldl_J"} : () -> !eco.value
    "eco.dbg"(%l_string_foldl_J, %u1) {arg_type_ids = array<i64: 4, 0>} : (!eco.value, i64) -> ()
    %b2 = "eco.box"(%d1) : (f64) -> !eco.value
    %r2 = "eco.call"(%sd, %b2, %s) {callee = @Elm_Kernel_String_foldl} : (!eco.value, !eco.value, !eco.value) -> !eco.value
    %u2 = "eco.unbox"(%r2) : (!eco.value) -> f64
    %l_string_foldl_D = "eco.string_literal"() {value = "string_foldl_D"} : () -> !eco.value
    "eco.dbg"(%l_string_foldl_D, %u2) {arg_type_ids = array<i64: 4, 1>} : (!eco.value, f64) -> ()
    %b3 = "eco.box"(%cz) : (i32) -> !eco.value
    %r3 = "eco.call"(%sc, %b3, %s) {callee = @Elm_Kernel_String_foldl} : (!eco.value, !eco.value, !eco.value) -> !eco.value
    %u3 = "eco.unbox"(%r3) : (!eco.value) -> i32
    %l_string_foldl_C = "eco.string_literal"() {value = "string_foldl_C"} : () -> !eco.value
    "eco.dbg"(%l_string_foldl_C, %u3) {arg_type_ids = array<i64: 4, 2>} : (!eco.value, i32) -> ()
    %b4 = "eco.box"(%j7) : (i64) -> !eco.value
    %r4 = "eco.call"(%sj, %b4, %s) {callee = @Elm_Kernel_String_foldr} : (!eco.value, !eco.value, !eco.value) -> !eco.value
    %u4 = "eco.unbox"(%r4) : (!eco.value) -> i64
    %l_string_foldr_J = "eco.string_literal"() {value = "string_foldr_J"} : () -> !eco.value
    "eco.dbg"(%l_string_foldr_J, %u4) {arg_type_ids = array<i64: 4, 0>} : (!eco.value, i64) -> ()
    %b5 = "eco.box"(%d1) : (f64) -> !eco.value
    %r5 = "eco.call"(%sd, %b5, %s) {callee = @Elm_Kernel_String_foldr} : (!eco.value, !eco.value, !eco.value) -> !eco.value
    %u5 = "eco.unbox"(%r5) : (!eco.value) -> f64
    %l_string_foldr_D = "eco.string_literal"() {value = "string_foldr_D"} : () -> !eco.value
    "eco.dbg"(%l_string_foldr_D, %u5) {arg_type_ids = array<i64: 4, 1>} : (!eco.value, f64) -> ()
    %b6 = "eco.box"(%cz) : (i32) -> !eco.value
    %r6 = "eco.call"(%sc, %b6, %s) {callee = @Elm_Kernel_String_foldr} : (!eco.value, !eco.value, !eco.value) -> !eco.value
    %u6 = "eco.unbox"(%r6) : (!eco.value) -> i32
    %l_string_foldr_C = "eco.string_literal"() {value = "string_foldr_C"} : () -> !eco.value
    "eco.dbg"(%l_string_foldr_C, %u6) {arg_type_ids = array<i64: 4, 2>} : (!eco.value, i32) -> ()
    %b7 = "eco.box"(%j7) : (i64) -> !eco.value
    %h7 = "eco.call"(%b7) {callee = @Eco_Kernel_FNV_hash} : (!eco.value) -> i64
    %l_hash_J = "eco.string_literal"() {value = "hash_J"} : () -> !eco.value
    "eco.dbg"(%l_hash_J, %h7) {arg_type_ids = array<i64: 4, 0>} : (!eco.value, i64) -> ()
    %b8 = "eco.box"(%d1) : (f64) -> !eco.value
    %h8 = "eco.call"(%b8) {callee = @Eco_Kernel_FNV_hash} : (!eco.value) -> i64
    %l_hash_D = "eco.string_literal"() {value = "hash_D"} : () -> !eco.value
    "eco.dbg"(%l_hash_D, %h8) {arg_type_ids = array<i64: 4, 0>} : (!eco.value, i64) -> ()
    %b9 = "eco.box"(%cz) : (i32) -> !eco.value
    %h9 = "eco.call"(%b9) {callee = @Eco_Kernel_FNV_hash} : (!eco.value) -> i64
    %l_hash_C = "eco.string_literal"() {value = "hash_C"} : () -> !eco.value
    "eco.dbg"(%l_hash_C, %h9) {arg_type_ids = array<i64: 4, 0>} : (!eco.value, i64) -> ()
    %bs = "eco.box"(%j7) : (i64) -> !eco.value
    %hs = "eco.call"(%bs) {callee = @Eco_Kernel_FNV_hash} : (!eco.value) -> i64
    %l_hash_shared = "eco.string_literal"() {value = "hash_shared"} : () -> !eco.value
    "eco.dbg"(%l_hash_shared, %hs) {arg_type_ids = array<i64: 4, 0>} : (!eco.value, i64) -> ()
    // The box's second use needs it boxed (untyped debug print: an Int-typed one would unbox it, the
    // dbg rule of closures-and-calls.md §14.5, and the box would fold away).
    "eco.dbg"(%bs) : (!eco.value) -> ()
    %hf = "eco.papCreate"() {arity = 1 : i64, function = @half, num_captured = 0 : i64} : () -> !eco.value
    %n5 = "arith.constant"() <{value = 5 : i64}> : () -> i64
    %z0 = "arith.constant"() <{value = 0 : i64}> : () -> i64
    %arr = "eco.call"(%n5, %z0, %hf) {callee = @Elm_Kernel_JsArray_initialize_Int_Float} : (i64, i64, !eco.value) -> !eco.value
    %i3 = "arith.constant"() <{value = 3 : i64}> : () -> i64
    %g = "eco.call"(%i3, %arr) {callee = @Elm_Kernel_JsArray_unsafeGet_Int} : (i64, !eco.value) -> !eco.value
    %gf = "eco.unbox"(%g) : (!eco.value) -> f64
    %l_unsafeGet_D = "eco.string_literal"() {value = "unsafeGet_D"} : () -> !eco.value
    "eco.dbg"(%l_unsafeGet_D, %gf) {arg_type_ids = array<i64: 4, 1>} : (!eco.value, f64) -> ()
    // Debug.log of the boxed kernel result with a Float type id: the lowering unboxes it for Rt.dbg2D,
    // so the call takes its result twin (closures-and-calls.md §14.5, the dbg rule).
    %g2 = "eco.call"(%i3, %arr) {callee = @Elm_Kernel_JsArray_unsafeGet_Int} : (i64, !eco.value) -> !eco.value
    %l_unsafeGet_dbg = "eco.string_literal"() {value = "unsafeGet_dbg"} : () -> !eco.value
    "eco.dbg"(%l_unsafeGet_dbg, %g2) {arg_type_ids = array<i64: 4, 1>} : (!eco.value, !eco.value) -> ()
    %af = "eco.papCreate"() {arity = 2 : i64, function = @addF, num_captured = 0 : i64} : () -> !eco.value
    %b10 = "eco.box"(%d1) : (f64) -> !eco.value
    %r10 = "eco.call"(%af, %b10, %arr) {callee = @Elm_Kernel_JsArray_foldl} : (!eco.value, !eco.value, !eco.value) -> !eco.value
    %u10 = "eco.unbox"(%r10) : (!eco.value) -> f64
    %l_array_foldl_D = "eco.string_literal"() {value = "array_foldl_D"} : () -> !eco.value
    "eco.dbg"(%l_array_foldl_D, %u10) {arg_type_ids = array<i64: 4, 1>} : (!eco.value, f64) -> ()
    %b11 = "eco.box"(%d1) : (f64) -> !eco.value
    %r11 = "eco.call"(%af, %b11, %arr) {callee = @Elm_Kernel_JsArray_foldr} : (!eco.value, !eco.value, !eco.value) -> !eco.value
    %u11 = "eco.unbox"(%r11) : (!eco.value) -> f64
    %l_array_foldr_D = "eco.string_literal"() {value = "array_foldr_D"} : () -> !eco.value
    "eco.dbg"(%l_array_foldr_D, %u11) {arg_type_ids = array<i64: 4, 1>} : (!eco.value, f64) -> ()
    %unit = "eco.constant"() {kind = 2 : i32} : () -> !eco.value
    "eco.return"(%unit) : (!eco.value) -> ()
  }) : () -> ()
  "eco.type_table"() {types = [[0, 0, 0], [1, 0, 1], [2, 0, 2], [3, 0, 3], [4, 0, 4], [5, 0, 5]], fields = [], ctors = [], func_args = [], strings = []} : () -> ()
}) : () -> ()
