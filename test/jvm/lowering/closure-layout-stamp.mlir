// A stamp names an evaluator valid for the closure's capture layout, not the closure's class
// (closures-and-calls.md §6.2, §8, §10): AbiCloning stamps a layout group's representative (@rep$cap), and
// any instance of the group (@copy$cap, the same code under another symbol, as in
// eco-system/WebSocketUrlTest's lambda_594 / lambda_611) may reach the site. The stamped site and
// the template's eco.project.closure read the captures by position from the layout's class
// (eco/program/fn/caps/CapsJO, shared by both targets) and call the stamped evaluator: no
// ClassCastException, the same result as natively. A self-capturing pair checks that a self slot is
// a real field of the layout class (the representative reads it by position).
// CHECK: rep: 41
// CHECK: copy: 75
// CHECK: fold_rep: 30
// CHECK: fold_copy: 70
// CHECK: self_copy: 120
// MAP: @caps	eco/program/fn/caps/CapsJO	JO
"builtin.module"() ({
  // acc + k * x (the string capture is carried, not read), twice under two symbols.
  "func.func"() <{function_type = (i64, !eco.value, i64, i64) -> i64, sym_name = "rep$cap", sym_visibility = "private"}> ({
  ^bb0(%k: i64, %s: !eco.value, %x: i64, %acc: i64):
    %m = "eco.int.mul"(%k, %x) : (i64, i64) -> i64
    %r = "eco.int.add"(%acc, %m) : (i64, i64) -> i64
    "eco.return"(%r) : (i64) -> ()
  }) : () -> ()
  "func.func"() <{function_type = (i64, !eco.value, i64, i64) -> i64, sym_name = "copy$cap", sym_visibility = "private"}> ({
  ^bb0(%k: i64, %s: !eco.value, %x: i64, %acc: i64):
    %m = "eco.int.mul"(%k, %x) : (i64, i64) -> i64
    %r = "eco.int.add"(%acc, %m) : (i64, i64) -> i64
    "eco.return"(%r) : (i64) -> ()
  }) : () -> ()
  // The stamped site: the representative's evaluator over whatever instance arrives.
  "func.func"() <{function_type = (!eco.value, i64, i64) -> i64, sym_name = "useStamped", sym_visibility = "private"}> ({
  ^bb0(%f: !eco.value, %x: i64, %acc: i64):
    %r = "eco.papExtend"(%f, %x, %acc) <{_call_kind = "singleton_fast", _fast_evaluator = @rep$cap, remaining_arity = 2 : i64, slot_kinds = array<i8: 1, 1>}> {_capture_abi = [i64, !eco.value]} : (!eco.value, i64, i64) -> i64
    "eco.return"(%r) : (i64) -> ()
  }) : () -> ()
  // A template whose callee is the representative, its captures projected from the callback.
  "func.func"() <{function_type = (!eco.value, !eco.value) -> i64, sym_name = "foldStamped", sym_visibility = "private"}> ({
  ^bb0(%f: !eco.value, %l: !eco.value):
    %k = "eco.project.closure"(%f) <{index = 0 : i64, is_unboxed = true}> : (!eco.value) -> i64
    %s = "eco.project.closure"(%f) <{index = 1 : i64, is_unboxed = false}> : (!eco.value) -> !eco.value
    %z = "arith.constant"() <{value = 0 : i64}> : () -> i64
    %r = "eco.list.foldl"(%f, %z, %l, %k, %s) {callee = @rep$cap, in_kinds = array<i64: 1>, result_kind = 1 : i64} : (!eco.value, i64, !eco.value, i64, !eco.value) -> i64
    "eco.return"(%r) : (i64) -> ()
  }) : () -> ()
  // n! through a self capture, twice under two symbols; the stamped site names the first.
  "func.func"() <{function_type = (!eco.value, i64) -> i64, sym_name = "factRep$cap", sym_visibility = "private"}> ({
  ^bb0(%self: !eco.value, %n: i64):
    %c1 = "arith.constant"() <{value = 1 : i64}> : () -> i64
    %le = "eco.int.le"(%n, %c1) : (i64, i64) -> i1
    %r = "eco.case"(%le) ({
      "eco.yield"(%c1) : (i64) -> ()
    }, {
      %m = "eco.int.sub"(%n, %c1) : (i64, i64) -> i64
      %f = "eco.papExtend"(%self, %m) <{_call_kind = "singleton_fast", _fast_evaluator = @factRep$cap, remaining_arity = 1 : i64, slot_kinds = array<i8: 1>}> {_capture_abi = [!eco.value]} : (!eco.value, i64) -> i64
      %p = "eco.int.mul"(%n, %f) : (i64, i64) -> i64
      "eco.yield"(%p) : (i64) -> ()
    }) {case_kind = "bool", tags = array<i64: 1, 0>} : (i1) -> i64
    "eco.return"(%r) : (i64) -> ()
  }) : () -> ()
  "func.func"() <{function_type = (!eco.value, i64) -> i64, sym_name = "factCopy$cap", sym_visibility = "private"}> ({
  ^bb0(%self: !eco.value, %n: i64):
    %c1 = "arith.constant"() <{value = 1 : i64}> : () -> i64
    %le = "eco.int.le"(%n, %c1) : (i64, i64) -> i1
    %r = "eco.case"(%le) ({
      "eco.yield"(%c1) : (i64) -> ()
    }, {
      %m = "eco.int.sub"(%n, %c1) : (i64, i64) -> i64
      %f = "eco.papExtend"(%self, %m) <{_call_kind = "singleton_fast", _fast_evaluator = @factRep$cap, remaining_arity = 1 : i64, slot_kinds = array<i8: 1>}> {_capture_abi = [!eco.value]} : (!eco.value, i64) -> i64
      %p = "eco.int.mul"(%n, %f) : (i64, i64) -> i64
      "eco.yield"(%p) : (i64) -> ()
    }) {case_kind = "bool", tags = array<i64: 1, 0>} : (i1) -> i64
    "eco.return"(%r) : (i64) -> ()
  }) : () -> ()
  "func.func"() <{function_type = (!eco.value, i64) -> i64, sym_name = "useFact", sym_visibility = "private"}> ({
  ^bb0(%f: !eco.value, %n: i64):
    %r = "eco.papExtend"(%f, %n) <{_call_kind = "singleton_fast", _fast_evaluator = @factRep$cap, remaining_arity = 1 : i64, slot_kinds = array<i8: 1>}> {_capture_abi = [!eco.value]} : (!eco.value, i64) -> i64
    "eco.return"(%r) : (i64) -> ()
  }) : () -> ()
  "func.func"() <{function_type = () -> !eco.value, sym_name = "main", sym_visibility = "private"}> ({
    %s = "eco.string_literal"() {value = "s"} : () -> !eco.value
    %k3 = "arith.constant"() <{value = 3 : i64}> : () -> i64
    %k7 = "arith.constant"() <{value = 7 : i64}> : () -> i64
    %crep = "eco.papCreate"(%k3, %s) {arity = 4 : i64, function = @rep$cap, num_captured = 2 : i64, slot_kinds = array<i8: 1, 0>} : (i64, !eco.value) -> !eco.value
    %ccopy = "eco.papCreate"(%k7, %s) {arity = 4 : i64, function = @copy$cap, num_captured = 2 : i64, slot_kinds = array<i8: 1, 0>} : (i64, !eco.value) -> !eco.value
    %x4 = "arith.constant"() <{value = 4 : i64}> : () -> i64
    %x5 = "arith.constant"() <{value = 5 : i64}> : () -> i64
    %a29 = "arith.constant"() <{value = 29 : i64}> : () -> i64
    %a40 = "arith.constant"() <{value = 40 : i64}> : () -> i64
    %r1 = "eco.call"(%crep, %x4, %a29) {callee = @useStamped} : (!eco.value, i64, i64) -> i64
    %l1 = "eco.string_literal"() {value = "rep"} : () -> !eco.value
    "eco.dbg"(%l1, %r1) {arg_type_ids = array<i64: 4, 0>} : (!eco.value, i64) -> ()
    %r2 = "eco.call"(%ccopy, %x5, %a40) {callee = @useStamped} : (!eco.value, i64, i64) -> i64
    %l2 = "eco.string_literal"() {value = "copy"} : () -> !eco.value
    "eco.dbg"(%l2, %r2) {arg_type_ids = array<i64: 4, 0>} : (!eco.value, i64) -> ()
    %nil = "eco.constant"() {kind = 2 : i32} : () -> !eco.value
    %e1 = "arith.constant"() <{value = 1 : i64}> : () -> i64
    %e2 = "arith.constant"() <{value = 2 : i64}> : () -> i64
    %e3 = "arith.constant"() <{value = 3 : i64}> : () -> i64
    %e4 = "arith.constant"() <{value = 4 : i64}> : () -> i64
    %c4 = "eco.construct.list"(%e4, %nil) {head_kind = 1 : i64, head_unboxed = true} : (i64, !eco.value) -> !eco.value
    %c3 = "eco.construct.list"(%e3, %c4) {head_kind = 1 : i64, head_unboxed = true} : (i64, !eco.value) -> !eco.value
    %c2 = "eco.construct.list"(%e2, %c3) {head_kind = 1 : i64, head_unboxed = true} : (i64, !eco.value) -> !eco.value
    %c1 = "eco.construct.list"(%e1, %c2) {head_kind = 1 : i64, head_unboxed = true} : (i64, !eco.value) -> !eco.value
    %f1 = "eco.call"(%crep, %c1) {callee = @foldStamped} : (!eco.value, !eco.value) -> i64
    %l3 = "eco.string_literal"() {value = "fold_rep"} : () -> !eco.value
    "eco.dbg"(%l3, %f1) {arg_type_ids = array<i64: 4, 0>} : (!eco.value, i64) -> ()
    %c2b = "eco.construct.list"(%e2, %c3) {head_kind = 1 : i64, head_unboxed = true} : (i64, !eco.value) -> !eco.value
    %c1b = "eco.construct.list"(%e1, %c2b) {head_kind = 1 : i64, head_unboxed = true} : (i64, !eco.value) -> !eco.value
    %ccopy2 = "eco.papCreate"(%k7, %s) {arity = 4 : i64, function = @copy$cap, num_captured = 2 : i64, slot_kinds = array<i8: 1, 0>} : (i64, !eco.value) -> !eco.value
    %f2 = "eco.call"(%ccopy2, %c1b) {callee = @foldStamped} : (!eco.value, !eco.value) -> i64
    %l4 = "eco.string_literal"() {value = "fold_copy"} : () -> !eco.value
    "eco.dbg"(%l4, %f2) {arg_type_ids = array<i64: 4, 0>} : (!eco.value, i64) -> ()
    %ph = "eco.constant"() {kind = 2 : i32} : () -> !eco.value
    %fc = "eco.papCreate"(%ph) {arity = 2 : i64, function = @factCopy$cap, num_captured = 1 : i64, slot_kinds = array<i8: 0>, self_capture_indices = array<i64: 0>} : (!eco.value) -> !eco.value
    %fr = "eco.papCreate"(%ph) {arity = 2 : i64, function = @factRep$cap, num_captured = 1 : i64, slot_kinds = array<i8: 0>, self_capture_indices = array<i64: 0>} : (!eco.value) -> !eco.value
    %n5 = "arith.constant"() <{value = 5 : i64}> : () -> i64
    %r5 = "eco.call"(%fc, %n5) {callee = @useFact} : (!eco.value, i64) -> i64
    %l5 = "eco.string_literal"() {value = "self_copy"} : () -> !eco.value
    "eco.dbg"(%l5, %r5) {arg_type_ids = array<i64: 4, 0>} : (!eco.value, i64) -> ()
    %u = "eco.call"(%fr, %n5) {callee = @useFact} : (!eco.value, i64) -> i64
    %unit = "eco.constant"() {kind = 2 : i32} : () -> !eco.value
    "eco.return"(%unit) : (!eco.value) -> ()
  }) : () -> ()
  "eco.type_table"() {types = [[0, 0, 0], [1, 0, 1], [2, 0, 2], [3, 0, 3], [4, 0, 4], [5, 0, 5]], fields = [], ctors = [], func_args = [], strings = []} : () -> ()
}) : () -> ()
