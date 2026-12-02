// RUN: %ecoc %s -emit=jit 2>&1 | %FileCheck %s
//
// Test eco.bf.write.f32 special values: Inf, -Inf, 0.0, -0.0

module {
  func.func @main() -> i64 {
    // Allocate buffer for 4 f32 values
    %size = arith.constant 16 : i32
    %buffer = eco.bf.alloc %size : !eco.value
    %cursor0 = eco.bf.cursor.init %buffer : !eco.value -> !eco.bf.cursor

    // Write special values (little-endian)
    %inf = arith.constant 0x7FF0000000000000 : i64  // +Inf as f64 bits
    %inf_f64 = arith.bitcast %inf : i64 to f64
    %cursor1 = eco.bf.write.f32 %cursor0, %inf_f64 (le) : !eco.bf.cursor

    %neg_inf = arith.constant 0xFFF0000000000000 : i64  // -Inf as f64 bits
    %neg_inf_f64 = arith.bitcast %neg_inf : i64 to f64
    %cursor2 = eco.bf.write.f32 %cursor1, %neg_inf_f64 (le) : !eco.bf.cursor

    %zero_f = arith.constant 0.0 : f64
    %cursor3 = eco.bf.write.f32 %cursor2, %zero_f (le) : !eco.bf.cursor

    %neg_zero = arith.constant -0.0 : f64
    %cursor4 = eco.bf.write.f32 %cursor3, %neg_zero (le) : !eco.bf.cursor

    // Read back
    %read_cursor0 = eco.bf.decoder.cursor.init %buffer : !eco.value -> !eco.bf.cursor
    %r0, %read_cursor1 = eco.bf.read.f32 %read_cursor0 (le) : f64, !eco.bf.cursor
    %r1, %read_cursor2 = eco.bf.read.f32 %read_cursor1 (le) : f64, !eco.bf.cursor
    %r2, %read_cursor3 = eco.bf.read.f32 %read_cursor2 (le) : f64, !eco.bf.cursor
    %r3, %read_cursor4 = eco.bf.read.f32 %read_cursor3 (le) : f64, !eco.bf.cursor

    eco.dbg %r0 : f64
    // CHECK: Infinity
    eco.dbg %r1 : f64
    // CHECK: -Infinity
    eco.dbg %r2 : f64
    // CHECK: 0
    eco.dbg %r3 : f64
    // CHECK: 0

    %zero = arith.constant 0 : i64
    return %zero : i64
  }
}
