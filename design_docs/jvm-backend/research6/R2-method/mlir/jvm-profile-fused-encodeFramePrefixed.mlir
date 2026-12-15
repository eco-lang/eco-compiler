  func.func private @BytesFrame_encodeFramePrefixed_$_3516(%arg0: !eco.value) -> !eco.value attributes {eco.logical_param_types = ["cons:v:v"], eco.logical_result_types = ["value"]} {
    %0 = "eco.call"(%arg0) <{callee = @List_length_$_3551}> : (!eco.value) -> i64
    %c4_i32 = arith.constant 4 : i32
    %1 = "eco.call"(%arg0) <{callee = @List_length_$_3551}> : (!eco.value) -> i64
    %2 = arith.trunci %1 : i64 to i32
    %c16_i32 = arith.constant 16 : i32
    %3 = arith.muli %2, %c16_i32 : i32
    %4 = arith.addi %c4_i32, %3 : i32
    %buffer, %cursor = eco.span.alloc %4 : i32 -> !eco.value, !eco.span.cursor<bytes, u8>
    %5 = eco.span.write_scalar %buffer, %cursor, %0 u32(le) : i64 -> !eco.span.cursor<bytes, u8>
    %6:2 = scf.while (%arg1 = %5, %arg2 = %arg0) : (!eco.span.cursor<bytes, u8>, !eco.value) -> (!eco.span.cursor<bytes, u8>, !eco.value) {
      %7 = eco.get_tag %arg2 : !eco.value -> i32
      %c65533_i32 = arith.constant 65533 : i32
      %8 = arith.cmpi eq, %7, %c65533_i32 : i32
      %true = arith.constant true
      %9 = arith.xori %8, %true : i1
      scf.condition(%9) %arg1, %arg2 : !eco.span.cursor<bytes, u8>, !eco.value
    } do {
    ^bb0(%arg1: !eco.span.cursor<bytes, u8>, %arg2: !eco.value):
      %7 = eco.project.list_head %arg2 : !eco.value -> !eco.value
      %8 = eco.project.list_tail %arg2 : !eco.value -> !eco.value
      %9 = eco.project.custom %7[0] <layout = [0]> : !eco.value -> !eco.value
      %10 = eco.project.record %9[0] <layout = [1, 2, 2, 2]> : !eco.value -> i64
      %11 = eco.span.write_scalar %buffer, %arg1, %10 u32(le) : i64 -> !eco.span.cursor<bytes, u8>
      %12 = eco.project.custom %7[0] <layout = [0]> : !eco.value -> !eco.value
      %13 = eco.project.record %12[1] <layout = [1, 2, 2, 2]> : !eco.value -> f64
      %14 = eco.span.write_scalar %buffer, %11, %13 f32(le) : f64 -> !eco.span.cursor<bytes, u8>
      %15 = eco.project.custom %7[0] <layout = [0]> : !eco.value -> !eco.value
      %16 = eco.project.record %15[2] <layout = [1, 2, 2, 2]> : !eco.value -> f64
      %17 = eco.span.write_scalar %buffer, %14, %16 f32(le) : f64 -> !eco.span.cursor<bytes, u8>
      %18 = eco.project.custom %7[0] <layout = [0]> : !eco.value -> !eco.value
      %19 = eco.project.record %18[3] <layout = [1, 2, 2, 2]> : !eco.value -> f64
      %20 = eco.span.write_scalar %buffer, %17, %19 f32(le) : f64 -> !eco.span.cursor<bytes, u8>
      scf.yield %20, %8 : !eco.span.cursor<bytes, u8>, !eco.value
    }
    eco.span.finish %buffer, %6#0 : !eco.value, !eco.span.cursor<bytes, u8>
    eco.return %buffer : !eco.value
  }
