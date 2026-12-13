  func.func private @HashedSpineTest_viaIf_$_66(%arg0: i64) -> !eco.value attributes {eco.logical_param_types = ["i64"], eco.logical_result_types = ["custom:0:1:v"]} {
    %c0_i64 = arith.constant 0 : i64
    %0 = eco.int.gt %arg0, %c0_i64 : i64
    %1 = eco.case %0 : i1 [1, 0] -> (!eco.value) {case_kind = "bool"} {
      %3 = eco.construct.custom(%arg0) <tag = 0, size = 1, constructor = "A", slot_kinds = [1]> : (i64) -> !eco.value
      eco.yield %3 : !eco.value
    }, {
      %3 = eco.string_literal "neg" : !eco.value
      %4 = eco.constant.null_cons 2 : !eco.value
      %5 = "eco.call"(%4) <{callee = @Eco_Kernel_FNV_hashed}> {eco.cse_safe} : (!eco.value) -> !eco.value
      %6 = eco.construct.custom(%3, %5) <tag = 1, size = 2, constructor = "B", slot_kinds = [0, 0]> : (!eco.value, !eco.value) -> !eco.value
      eco.yield %6 : !eco.value
    }
    %2 = "eco.call"(%1) <{callee = @Eco_Kernel_FNV_hashed}> {eco.cse_safe} : (!eco.value) -> !eco.value
    eco.return %2 : !eco.value
  }
  func.func private @HashedSpineTest_A_$_67(%arg0: i64) -> !eco.value attributes {eco.logical_param_types = [], eco.logical_result_types = ["value"]} {
