  "func.func"() ({
      ^bb0(%triangles: !eco.value):
        %1 = "arith.constant"() {value = 0 : i32} : () -> i32 
        %2, %3 = "scf.while"(%1, %triangles) ({
            ^bb0(%4: i32, %5: !eco.value):
              %6 = "eco.get_tag"(%5) {_operand_types = [!eco.value]} : (!eco.value) -> i32 
              %7 = "arith.constant"() {value = 65533 : i32} : () -> i32 
              %8 = "arith.cmpi"(%6, %7) {_operand_types = [i32, i32], predicate = 1} : (i32, i32) -> i1 
              "scf.condition"(%8, %4, %5) {_operand_types = [i1, i32, !eco.value]} : (i1, i32, !eco.value) -> () 
        }, {
            ^bb0(%9: i32, %10: !eco.value):
              %11 = "eco.project.list_tail"(%10) {_operand_types = [!eco.value]} : (!eco.value) -> !eco.value 
              %12 = "arith.constant"() {value = 1 : i32} : () -> i32 
              %13 = "arith.addi"(%9, %12) : (i32, i32) -> i32 
              "scf.yield"(%13, %11) {_operand_types = [i32, !eco.value]} : (i32, !eco.value) -> () 
        }) {_operand_types = [i32, !eco.value]} : (i32, !eco.value) -> (i32, !eco.value) 
        %14 = "arith.constant"() {value = 16 : i32} : () -> i32 
        %15 = "arith.muli"(%2, %14) {_operand_types = [i32, i32]} : (i32, i32) -> i32 
        %16, %17 = "eco.span.alloc"(%15) {_operand_types = [i32]} : (i32) -> (!eco.value, !eco.span.cursor<bytes, u8>) 
        %18, %19 = "scf.while"(%17, %triangles) ({
            ^bb0(%20: !eco.span.cursor<bytes, u8>, %21: !eco.value):
              %22 = "eco.get_tag"(%21) {_operand_types = [!eco.value]} : (!eco.value) -> i32 
              %23 = "arith.constant"() {value = 65533 : i32} : () -> i32 
              %24 = "arith.cmpi"(%22, %23) {_operand_types = [i32, i32], predicate = 0} : (i32, i32) -> i1 
              %25 = "arith.constant"() {value = 1 : i1} : () -> i1 
              %26 = "arith.xori"(%24, %25) {_operand_types = [i1, i1]} : (i1, i1) -> i1 
              "scf.condition"(%26, %20, %21) {_operand_types = [i1, !eco.span.cursor<bytes, u8>, !eco.value]} : (i1, !eco.span.cursor<bytes, u8>, !eco.value) -> () 
        }, {
            ^bb0(%27: !eco.span.cursor<bytes, u8>, %28: !eco.value):
              %29 = "eco.project.list_head"(%28) {_operand_types = [!eco.value]} : (!eco.value) -> !eco.value 
              %30 = "eco.project.list_tail"(%28) {_operand_types = [!eco.value]} : (!eco.value) -> !eco.value 
              %31 = "eco.project.record"(%29) {_operand_types = [!eco.value], field_index = 0} : (!eco.value) -> i64 
              %32 = "eco.span.write_scalar"(%16, %27, %31) {_operand_types = [!eco.value, !eco.span.cursor<bytes, u8>, i64], endian = 0 : i32, scalar = 3 : i32} : (!eco.value, !eco.span.cursor<bytes, u8>, i64) -> !eco.span.cursor<bytes, u8> 
              %33 = "eco.project.record"(%29) {_operand_types = [!eco.value], field_index = 1} : (!eco.value) -> f64 
              %34 = "eco.span.write_scalar"(%16, %32, %33) {_operand_types = [!eco.value, !eco.span.cursor<bytes, u8>, f64], endian = 0 : i32, scalar = 5 : i32} : (!eco.value, !eco.span.cursor<bytes, u8>, f64) -> !eco.span.cursor<bytes, u8> 
              %35 = "eco.project.record"(%29) {_operand_types = [!eco.value], field_index = 2} : (!eco.value) -> f64 
              %36 = "eco.span.write_scalar"(%16, %34, %35) {_operand_types = [!eco.value, !eco.span.cursor<bytes, u8>, f64], endian = 0 : i32, scalar = 5 : i32} : (!eco.value, !eco.span.cursor<bytes, u8>, f64) -> !eco.span.cursor<bytes, u8> 
              %37 = "eco.project.record"(%29) {_operand_types = [!eco.value], field_index = 3} : (!eco.value) -> f64 
              %38 = "eco.span.write_scalar"(%16, %36, %37) {_operand_types = [!eco.value, !eco.span.cursor<bytes, u8>, f64], endian = 0 : i32, scalar = 5 : i32} : (!eco.value, !eco.span.cursor<bytes, u8>, f64) -> !eco.span.cursor<bytes, u8> 
              "scf.yield"(%38, %30) {_operand_types = [!eco.span.cursor<bytes, u8>, !eco.value]} : (!eco.span.cursor<bytes, u8>, !eco.value) -> () 
        }) {_operand_types = [!eco.span.cursor<bytes, u8>, !eco.value]} : (!eco.span.cursor<bytes, u8>, !eco.value) -> (!eco.span.cursor<bytes, u8>, !eco.value) 
        "eco.span.finish"(%16, %18) {_operand_types = [!eco.value, !eco.span.cursor<bytes, u8>]} : (!eco.value, !eco.span.cursor<bytes, u8>) -> () 
        "eco.return"(%16) {_operand_types = [!eco.value]} : (!eco.value) -> () 
  }) {eco.logical_param_types = ["cons:v:v"], eco.logical_result_types = ["value"], function_type = (!eco.value) -> (!eco.value), sym_name = "BytesFrame_encodeFrame_$_78", sym_visibility = "private"} : () -> () 
