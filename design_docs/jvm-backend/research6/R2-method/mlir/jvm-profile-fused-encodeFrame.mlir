  func.func private @BytesFrame_encodeFrame_$_3560(%arg0: !eco.value) -> !eco.value attributes {eco.logical_param_types = ["cons:v:v"], eco.logical_result_types = ["value"]} {
    %c0_i32 = arith.constant 0 : i32
    %0:2 = scf.while (%arg1 = %c0_i32, %arg2 = %arg0) : (i32, !eco.value) -> (i32, !eco.value) {
      %3 = eco.get_tag %arg2 : !eco.value -> i32
      %c65533_i32 = arith.constant 65533 : i32
      %4 = arith.cmpi ne, %3, %c65533_i32 : i32
      scf.condition(%4) %arg1, %arg2 : i32, !eco.value
    } do {
    ^bb0(%arg1: i32, %arg2: !eco.value):
      %3 = eco.project.list_tail %arg2 : !eco.value -> !eco.value
      %c1_i32 = arith.constant 1 : i32
      %4 = arith.addi %arg1, %c1_i32 : i32
      scf.yield %4, %3 : i32, !eco.value
    }
    %c16_i32 = arith.constant 16 : i32
    %1 = arith.muli %0#0, %c16_i32 : i32
    %buffer, %cursor = eco.span.alloc %1 : i32 -> !eco.value, !eco.span.cursor<bytes, u8>
    %2:2 = scf.while (%arg1 = %cursor, %arg2 = %arg0) : (!eco.span.cursor<bytes, u8>, !eco.value) -> (!eco.span.cursor<bytes, u8>, !eco.value) {
      %3 = eco.get_tag %arg2 : !eco.value -> i32
      %c65533_i32 = arith.constant 65533 : i32
      %4 = arith.cmpi eq, %3, %c65533_i32 : i32
      %true = arith.constant true
      %5 = arith.xori %4, %true : i1
      scf.condition(%5) %arg1, %arg2 : !eco.span.cursor<bytes, u8>, !eco.value
    } do {
    ^bb0(%arg1: !eco.span.cursor<bytes, u8>, %arg2: !eco.value):
      %3 = eco.project.list_head %arg2 : !eco.value -> !eco.value
      %4 = eco.project.list_tail %arg2 : !eco.value -> !eco.value
      %5 = eco.project.custom %3[0] <layout = [0]> : !eco.value -> !eco.value
      %6 = eco.project.record %5[0] <layout = [1, 2, 2, 2]> : !eco.value -> i64
      %7 = eco.span.write_scalar %buffer, %arg1, %6 u32(le) : i64 -> !eco.span.cursor<bytes, u8>
      %8 = eco.project.custom %3[0] <layout = [0]> : !eco.value -> !eco.value
      %9 = eco.project.record %8[1] <layout = [1, 2, 2, 2]> : !eco.value -> f64
      %10 = eco.span.write_scalar %buffer, %7, %9 f32(le) : f64 -> !eco.span.cursor<bytes, u8>
      %11 = eco.project.custom %3[0] <layout = [0]> : !eco.value -> !eco.value
      %12 = eco.project.record %11[2] <layout = [1, 2, 2, 2]> : !eco.value -> f64
      %13 = eco.span.write_scalar %buffer, %10, %12 f32(le) : f64 -> !eco.span.cursor<bytes, u8>
      %14 = eco.project.custom %3[0] <layout = [0]> : !eco.value -> !eco.value
      %15 = eco.project.record %14[3] <layout = [1, 2, 2, 2]> : !eco.value -> f64
      %16 = eco.span.write_scalar %buffer, %13, %15 f32(le) : f64 -> !eco.span.cursor<bytes, u8>
      scf.yield %16, %4 : !eco.span.cursor<bytes, u8>, !eco.value
