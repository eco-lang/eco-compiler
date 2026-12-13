  func.func private @TestHash_hash_$_103(%arg0: !eco.value) -> i64 attributes {eco.logical_param_types = ["tuple2:i:v"], eco.logical_result_types = ["i64"]} {
    %0 = eco.string_literal "Entry " : !eco.value
    %1 = "eco.call"() <{callee = @SeqSet_empty_$_2349}> : () -> !eco.value
    %2 = eco.project.custom %1[0] <layout = [0]> : !eco.value -> !eco.value
    %true = arith.constant true
    %3 = eco.project.custom %2[0] <layout = [0, 0]> : !eco.value -> !eco.value
    %4 = eco.project.custom %2[1] <layout = [0, 0]> : !eco.value -> !eco.value
    %c2166136261_i64 = arith.constant 2166136261 : i64
    %c256_i64 = arith.constant 256 : i64
    %5 = eco.hash.mix %c2166136261_i64, %c2166136261_i64 <kind = "marker", marker = 7> : i64 -> i64
    %6 = eco.project.tuple2 %arg0[0] <layout = [1, 0]> : !eco.value -> i64
    %7 = eco.hash.mix %5, %6 <kind = "int"> : i64 -> i64
    %8 = eco.project.tuple2 %arg0[1] <layout = [1, 0]> : !eco.value -> !eco.value
    %9 = eco.hash.mix %7, %8 <kind = "string"> : !eco.value -> i64
    %c0_i64 = arith.constant 0 : i64
    %10 = arith.cmpi sgt, %c256_i64, %c0_i64 : i64
    %11 = arith.select %10, %9, %c2166136261_i64 : i64
    %12 = arith.select %10, %c256_i64, %c256_i64 : i64
    %13 = eco.hash.finish %11 : i64
    %14 = eco.box %true : i1 -> !eco.value
    %15 = "eco.call"(%13, %arg0, %14, %3, %4) <{callee = @SeqDict_insertWithHash_$_2354}> : (i64, !eco.value, !eco.value, !eco.value, !eco.value) -> !eco.value
    %16 = eco.construct.custom(%15) <tag = 0, size = 1, constructor = "SeqSet_elm_builtin", slot_kinds = [0]> : (!eco.value) -> !eco.value
    %c185_i64 = arith.constant 185 : i64
    %17 = "eco.call"(%16, %c185_i64) <{callee = @Elm_Kernel_Debug_toString_typed}> : (!eco.value, i64) -> !eco.value
    %18 = "eco.call"(%0, %17) <{callee = @String_split_$_32}> : (!eco.value, !eco.value) -> !eco.value
