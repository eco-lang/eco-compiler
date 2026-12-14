// RUN: %ecoc %s -emit=llvm 2>&1 | %FileCheck %s --check-prefix=LLVM
//
// plans/native-vs-js-gaps.md N2: the list-cursor markers on one position of a walk are expanded together.
// `skipSmall` (the escape-slot walk of list_cursor_escape_slot.mlir) reads the element and steps the cursor at
// the same (node, idx): the node and a chunk's backing are read once for both, where each marker used to re-read
// them (and, before plans/native-perf-gaps-from-jvm-study.md P6.3, re-check them for forwarding: compiled code no
// longer calls eco_follow_forward); no branch weight marks the chunk arm cold (it made the register allocator spill
// around it); the step inside a chunk's run is a branch, its node and index merged by phis; and the walk's
// emptiness test reads the embedded-constant bit of the node word, with no load.
//
// LLVM: define {{.*}}@skipSmall(
// LLVM: %eco.curtagbits = ptrtoint ptr addrspace(1)
// LLVM: %eco.curtagv = select i1 %eco.curisnil, i32 65533, i32 1
// LLVM-NOT: @eco_follow_forward
// LLVM: %eco.stepnode = phi ptr addrspace(1)
// LLVM: %eco.stepidx = phi i64
// LLVM-NOT: !{!"branch_weights", i32 1048576

module {
  "func.func"() ({
      ^bb0(%limit: i64, %xs: !eco.value):
        %2 = "arith.constant"() {value = false} : () -> i1 
        %3 = "eco.constant"() {kind = 2 : i32} : () -> !eco.value 
        %4, %5, %6, %7 = "scf.while"(%limit, %xs, %2, %3) ({
            ^bb0(%8: i64, %9: !eco.value, %10: i1, %11: !eco.value):
              %13 = "arith.constant"() {value = true} : () -> i1 
              %12 = "arith.xori"(%10, %13) {_operand_types = [i1, i1]} : (i1, i1) -> i1 
              "scf.condition"(%12, %8, %9, %10, %11) {_operand_types = [i1, i64, !eco.value, i1, !eco.value]} : (i1, i64, !eco.value, i1, !eco.value) -> () 
        }, {
            ^bb0(%14: i64, %15: !eco.value, %16: i1, %17: !eco.value):
              %18 = "eco.get_tag"(%15) {_operand_types = [!eco.value]} : (!eco.value) -> i32 
              %19 = "arith.constant"() {value = 1 : i32} : () -> i32 
              %20 = "arith.cmpi"(%18, %19) {_operand_types = [i32, i32], predicate = 0 : i64} : (i32, i32) -> i1 
              %33, %34, %35, %36 = "eco.case"(%20) ({
                    %21 = "eco.project.list_head"(%15) {_operand_types = [!eco.value]} : (!eco.value) -> i64 
                    %22 = "eco.project.list_tail"(%15) {_operand_types = [!eco.value]} : (!eco.value) -> !eco.value 
                    %23 = "eco.int.lt"(%21, %14) {_operand_types = [i64, i64]} : (i64, i64) -> i1 
                    %27, %28, %29, %30 = "eco.case"(%23) ({
                          %24 = "arith.constant"() {value = false} : () -> i1 
                          %25 = "eco.constant"() {kind = 2 : i32} : () -> !eco.value 
                          "eco.yield"(%14, %22, %24, %25) {_operand_types = [i64, !eco.value, i1, !eco.value]} : (i64, !eco.value, i1, !eco.value) -> () 
                    }, {
                          %26 = "arith.constant"() {value = true} : () -> i1 
                          "eco.yield"(%14, %15, %26, %15) {_operand_types = [i64, !eco.value, i1, !eco.value]} : (i64, !eco.value, i1, !eco.value) -> () 
                    }) {_operand_types = [i1], case_kind = "bool", tags = array<i64: 1, 0>} : (i1) -> (i64, !eco.value, i1, !eco.value) 
                    "eco.yield"(%27, %28, %29, %30) {_operand_types = [i64, !eco.value, i1, !eco.value]} : (i64, !eco.value, i1, !eco.value) -> () 
              }, {
                    %31 = "eco.constant"() {kind = 2 : i32} : () -> !eco.value 
                    %32 = "arith.constant"() {value = true} : () -> i1 
                    "eco.yield"(%14, %15, %32, %31) {_operand_types = [i64, !eco.value, i1, !eco.value]} : (i64, !eco.value, i1, !eco.value) -> () 
              }) {_operand_types = [i1], case_kind = "bool", tags = array<i64: 1, 0>} : (i1) -> (i64, !eco.value, i1, !eco.value) 
              "scf.yield"(%33, %34, %35, %36) {_operand_types = [i64, !eco.value, i1, !eco.value]} : (i64, !eco.value, i1, !eco.value) -> () 
        }) {_operand_types = [i64, !eco.value, i1, !eco.value]} : (i64, !eco.value, i1, !eco.value) -> (i64, !eco.value, i1, !eco.value) 
        "eco.return"(%7) {_operand_types = [!eco.value]} : (!eco.value) -> () 
  }) {eco.logical_param_types = ["i64", "cons:i:v"], eco.logical_result_types = ["cons:i:v"], function_type = (i64, !eco.value) -> (!eco.value), sym_name = "skipSmall", sym_visibility = "private"} : () -> () 
  "func.func"() ({
        %3 = "arith.constant"() {value = 5 : i64} : () -> i64 
        %6 = "eco.constant"() {kind = 2 : i32} : () -> !eco.value 
        %0 = "eco.call"(%3, %6) <{_operand_types = [i64, !eco.value], callee = @skipSmall}> : (i64, !eco.value) -> !eco.value 
        "eco.return"(%0) {_operand_types = [!eco.value]} : (!eco.value) -> () 
  }) {eco.list_chunks, function_type = () -> (!eco.value), sym_name = "main", sym_visibility = "private"} : () -> () 
  "eco.type_table"() {ctors = [], fields = [], func_args = [], strings = [], types = [[0, 0, 4], [1, 0, 0], [2, 1, 1]]} : () -> () 
}
