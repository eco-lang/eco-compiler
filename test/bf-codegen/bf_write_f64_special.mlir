// RUN: %ecoc %s -emit=jit 2>&1 | %FileCheck %s
//
// Test eco.bf.write.f64 special values: Inf, -Inf, 0.0

module {
  func.func @main() -> i64 {
    // Allocate buffer for 3 f64 values
    %size = arith.constant 24 : i32
    %buffer = eco.bf.alloc %size : !eco.value
    %cursor0 = eco.bf.cursor.init %buffer : !eco.value -> !eco.bf.cursor

    // Write special values
    %inf = arith.constant 0x7FF0000000000000 : i64
    %inf_f64 = arith.bitcast %inf : i64 to f64
    %cursor1 = eco.bf.write.f64 %cursor0, %inf_f64 (le) : !eco.bf.cursor

    %neg_inf = arith.constant 0xFFF0000000000000 : i64
    %neg_inf_f64 = arith.bitcast %neg_inf : i64 to f64
    %cursor2 = eco.bf.write.f64 %cursor1, %neg_inf_f64 (le) : !eco.bf.cursor

    %zero_f = arith.constant 0.0 : f64
    %cursor3 = eco.bf.write.f64 %cursor2, %zero_f (le) : !eco.bf.cursor

    // Read back
    %read_cursor0 = eco.bf.decoder.cursor.init %buffer : !eco.value -> !eco.bf.cursor
    %r0, %read_cursor1 = eco.bf.read.f64 %read_cursor0 (le) : f64, !eco.bf.cursor
    %r1, %read_cursor2 = eco.bf.read.f64 %read_cursor1 (le) : f64, !eco.bf.cursor
    %r2, %read_cursor3 = eco.bf.read.f64 %read_cursor2 (le) : f64, !eco.bf.cursor

    eco.dbg %r0 : f64
    // CHECK: Infinity
    eco.dbg %r1 : f64
    // CHECK: -Infinity
    eco.dbg %r2 : f64
    // CHECK: 0

    %zero = arith.constant 0 : i64
    return %zero : i64
  }
}
