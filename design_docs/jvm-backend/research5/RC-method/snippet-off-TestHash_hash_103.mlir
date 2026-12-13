  func.func private @TestHash_hash_$_103(%arg0: !eco.value) -> i64 attributes {eco.logical_param_types = ["tuple2:i:v"], eco.logical_result_types = ["i64"]} {
    %0 = eco.string_literal "Entry " : !eco.value
    %1 = "eco.call"() <{callee = @SeqSet_empty_$_2349}> : () -> !eco.value
    %2 = eco.project.custom %1[0] <layout = [0]> : !eco.value -> !eco.value
    %true = arith.constant true
    %3 = eco.project.custom %2[0] <layout = [0, 0]> : !eco.value -> !eco.value
    %4 = eco.project.custom %2[1] <layout = [0, 0]> : !eco.value -> !eco.value
    %5 = "eco.call"(%arg0) <{callee = @Eco_Kernel_FNV_hash}> {eco.cse_safe} : (!eco.value) -> i64
    %6 = eco.box %true : i1 -> !eco.value
    %7 = "eco.call"(%5, %arg0, %6, %3, %4) <{callee = @SeqDict_insertWithHash_$_2354}> : (i64, !eco.value, !eco.value, !eco.value, !eco.value) -> !eco.value
    %8 = eco.construct.custom(%7) <tag = 0, size = 1, constructor = "SeqSet_elm_builtin", slot_kinds = [0]> : (!eco.value) -> !eco.value
    %c185_i64 = arith.constant 185 : i64
    %9 = "eco.call"(%8, %c185_i64) <{callee = @Elm_Kernel_Debug_toString_typed}> : (!eco.value, i64) -> !eco.value
    %10 = "eco.call"(%0, %9) <{callee = @String_split_$_32}> : (!eco.value, !eco.value) -> !eco.value
    %11 = eco.get_tag %10 : !eco.value -> i32
    %c1_i32 = arith.constant 1 : i32
    %12 = arith.cmpi eq, %11, %c1_i32 : i32
